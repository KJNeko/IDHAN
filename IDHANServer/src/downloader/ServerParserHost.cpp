#include "ServerParserHost.hpp"

#include <folly/coro/Sleep.h>

#include <format>
#include <map>
#include <mutex>
#include <stdexcept>
#include <utility>
#include <vector>

#include "db/downloadSessions.hpp"
#include "db/downloaderCookies.hpp"
#include "db/downloaderSecrets.hpp"
#include "db/fileAnnotations.hpp"
#include "db/fileInfo.hpp"
#include "db/records.hpp"
#include "db/subscriptionRecommendations.hpp"
#include "db/subscriptionValues.hpp"
#include "db/subscriptions.hpp"
#include "filesystem/hashFile.hpp"
#include "filesystem/recordFilePath.hpp"
#include "httpapi/DownloaderStateFeed.hpp"
#include "httpapi/ImportBody.hpp"
#include "httpapi/helpers.hpp"
#include "httpapi/records.hpp"
#include "httpapi/tagHelpers.hpp"
#include "idhan/db/DBContext.hpp"
#include "idhan/db/DBError.hpp"
#include "idhan/downloader/HttpUrl.hpp"
#include "idhan/downloader/bindings/file/Blob.hpp"
#include "idhan/downloader/session/ParserHost.hpp"
#include "idhan/downloader/session/QueuedImport.hpp"
#include "idhan/downloader/session/SessionRequests.hpp"
#include "import/ImportFile.hpp"
#include "logging/log.hpp"
#include "splitTag.hpp"
#include "urls/UrlNormalization.hpp"

namespace idhan::downloader
{

static runtime::Task<> associateUrls(
	db::DBContext& db,
	const RecordID record,
	const Json::Value& metadata,
	const std::string& direct_url,
	const std::optional< std::int64_t > posted_at,
	const std::optional< std::int64_t > source_time )
{
	std::vector< helpers::CanonicalUrl > urls;
	std::vector< std::string > post_urls;
	const auto registry { helpers::urlClassRegistry() };
	const auto canonicalize = [ &registry ]( const std::string_view value, const std::string_view field )
	{
		auto url { helpers::identifyUrl( value, registry ) };
		if ( !url ) throw std::invalid_argument { std::format( "Invalid URL in {}", field ) };

		return std::move( *url );
	};
	const auto append = [ &urls, &canonicalize ]( const Json::Value& value, const std::string_view field )
	{
		if ( !value.isString() ) return;

		urls.push_back( canonicalize( value.asString(), field ) );
	};

	const auto& associated { metadata[ "urls" ] };
	if ( associated.isArray() )
	{
		for ( const auto& entry : associated )
		{
			if ( !entry.isObject() || !entry[ "url" ].isString() ) continue;

			auto url { canonicalize( entry[ "url" ].asString(), "metadata.urls[].url" ) };
			if ( url.type == URLType::post ) post_urls.push_back( url.url );
			urls.push_back( std::move( url ) );
		}
	}

	const auto& discovered { metadata[ "discoveredUrls" ] };
	if ( discovered.isArray() )
	{
		for ( const auto& entry : discovered ) append( entry, "metadata.discoveredUrls[]" );
	}

	std::string canonical_direct;
	if ( !direct_url.empty() )
	{
		auto direct { canonicalize( direct_url, "import URL" ) };
		canonical_direct = direct.url;
		if ( post_urls.empty() && direct.type == URLType::post ) post_urls.push_back( direct.url );
		urls.push_back( std::move( direct ) );
	}

	co_await httpapi::mapRecordUrls( db, record, urls );

	if ( canonical_direct.empty() && ( !posted_at || post_urls.empty() ) ) co_return;

	db::DBBindings bindings {};
	bindings.bind( canonical_direct );
	bindings.bind( source_time );
	bindings.bind( std::move( post_urls ) );
	bindings.bind( posted_at );
	co_await db
		.query(
			//language=postgresql
			R"SQL(
				WITH direct AS (SELECT url_id FROM urls WHERE url = $1),
				     typed AS (
				         UPDATE urls SET url_type = 'file'
				         FROM direct
				         WHERE urls.url_id = direct.url_id AND urls.url_type = 'unknown'
				     ), direct_time AS (
				         INSERT INTO url_times (url_id, source_time)
				         SELECT url_id, TIMESTAMP 'epoch' + $2::bigint * INTERVAL '1 microsecond'
				         FROM direct
				         WHERE $2::bigint IS NOT NULL
				         ON CONFLICT (url_id) DO UPDATE
				             SET source_time = EXCLUDED.source_time
				             WHERE EXCLUDED.source_time < url_times.source_time
				     )
				INSERT INTO url_post_times (url_id, posted_at)
				SELECT url_id, TIMESTAMP 'epoch' + $4::bigint * INTERVAL '1 microsecond'
				FROM urls
				WHERE url = ANY ($3::text[]) AND url_type = 'post' AND $4::bigint IS NOT NULL
				ORDER BY url_id
				ON CONFLICT (url_id) DO UPDATE
				    SET posted_at = EXCLUDED.posted_at
				    WHERE EXCLUDED.posted_at < url_post_times.posted_at
			)SQL",
			std::move( bindings ) )
		.result();
}

static runtime::Task<> associateTags(
	db::DBContext& db,
	const RecordID record,
	const std::string& domain,
	const Json::Value& tags )
{
	if ( !tags.isArray() ) co_return;

	std::vector< std::pair< std::string, std::string > > pairs;
	for ( const auto& tag : tags )
	{
		if ( tag.isString() ) pairs.push_back( splitTag( tag.asString() ) );
	}

	if ( pairs.empty() ) co_return;

	auto ids { co_await httpapi::resolveTagPairs( std::move( pairs ), db ) };
	httpapi::deduplicateIds( ids );

	const auto tag_domain { co_await httpapi::ensureTagDomain( domain, db ) };
	if ( !tag_domain ) throw std::runtime_error { "Could not create downloaded file tag domain: " + domain };

	co_await db::addRecordTagMappings( db, record, ids, tag_domain->domain.id );
}

static runtime::Task<> associateDomainTags( db::DBContext& db, const RecordID record, const Json::Value& tags )
{
	if ( !tags.isObject() ) co_return;

	for ( const auto& domain : tags.getMemberNames() ) co_await associateTags( db, record, domain, tags[ domain ] );
}

static runtime::Task<> associateAnnotations( db::DBContext& db, const RecordID record, const Json::Value& metadata )
{
	const auto& annotations { metadata[ "annotations" ] };
	if ( annotations.isNull() ) co_return;

	std::string post_url;
	for ( const auto& entry : metadata[ "urls" ] )
	{
		if ( !entry.isObject() || entry[ "type" ] != "post" || !entry[ "url" ].isString() ) continue;

		post_url = entry[ "url" ].asString();
		break;
	}

	if ( post_url.empty() ) throw std::invalid_argument { "Annotations require a post URL in metadata.urls[]" };

	auto canonical { helpers::canonicalizeUrl( post_url ) };
	if ( !canonical ) throw std::invalid_argument { "Invalid URL in metadata.urls[].url" };

	co_await db::replaceFileAnnotations( db, record, std::move( *canonical ), annotations );
}

struct ServerParserValues
{
	using Clock = std::chrono::steady_clock;

	struct Entry
	{
		std::string value;
		Clock::time_point expires;
		std::chrono::seconds lifetime;
	};

	std::mutex mutex;
	std::map< std::pair< std::string, std::string >, Entry > entries;
};

struct UrlImportState
{
	js::UrlLookupState lookup;
	std::optional< RecordID > present_record;
};

static runtime::Task< UrlImportState > inspectUrlImport( db::DBContext& db, const std::string& url )
{
	UrlImportState state {};
	for ( auto& spelling : helpers::urlSpellings( url ) )
	{
		const auto found { co_await db::recordsForUrl( db, std::move( spelling ) ) };
		if ( !found.type ) continue;

		state.lookup.seen = true;
		if ( *found.type != "file" )
		{
			if ( *found.type == "post" && state.lookup.type == js::UrlKind::unknown )
				state.lookup.type = js::UrlKind::post;
			continue;
		}

		state.lookup.type = js::UrlKind::direct;
		state.lookup.previously_imported |= found.previously_imported;
		for ( const auto record : found.stored_record_ids )
		{
			auto path {
				co_await filesystem::findPresentRecordFilePath( db, record, filesystem::MissingRecordPolicy::keep )
			};
			if ( !path || !*path ) continue;

			(void)co_await ( **path ).close();
			state.present_record = record;
			state.lookup.imported = true;
			co_return state;
		}
	}

	co_return state;
}

class ServerParserHost final : public ParserHost
{
	db::DBContext& m_db;
	std::shared_ptr< ServerParserValues > m_values;
	DownloadSessionID m_session;
	SessionUrlID m_item;
	ServerParserFollow m_follow;
	ServerParserImport m_queue_import;
	Json::Value m_inherited_tags;
	bool m_is_subscription;
	bool m_recommends_subscriptions;
	std::optional< SubscriptionID > m_subscription;
	ServerParserRecordLinked m_record_linked;
	ProgressObserver m_progress;
	std::shared_ptr< const ParserAuthorization > m_authorization;

	folly::coro::Task< ImportOutcome > finishImport(
		RecordID record,
		bool existing,
		Json::Value metadata,
		const std::string& source_url,
		std::optional< std::chrono::system_clock::time_point > posted_at,
		std::optional< std::chrono::system_clock::time_point > source_time );

  public:

	ProgressObserver progressObserver() const override { return m_progress; }

	ServerParserHost(
		db::DBContext& db,
		std::shared_ptr< ServerParserValues > values,
		const DownloadSessionID session,
		const SessionUrlID item,
		ServerParserFollow follow,
		ServerParserImport queue_import,
		Json::Value inherited_tags,
		const bool is_subscription,
		const bool recommends_subscriptions,
		const std::optional< SubscriptionID > subscription,
		ServerParserRecordLinked record_linked,
		ProgressObserver progress,
		std::shared_ptr< const ParserAuthorization > authorization ) :
	  m_db( db ),
	  m_values( std::move( values ) ),
	  m_session( session ),
	  m_item( item ),
	  m_follow( std::move( follow ) ),
	  m_queue_import( std::move( queue_import ) ),
	  m_inherited_tags( std::move( inherited_tags ) ),
	  m_is_subscription( is_subscription ),
	  m_recommends_subscriptions( recommends_subscriptions ),
	  m_subscription( subscription ),
	  m_record_linked( std::move( record_linked ) ),
	  m_progress( std::move( progress ) ),
	  m_authorization( std::move( authorization ) )
	{}

	[[nodiscard]] bool isSubscription() const override { return m_is_subscription; }

	folly::coro::Task< bool > seenUrl( std::string url ) override
	{
		co_return co_await db::downloadSessionSeenUrl( m_db, m_item, helpers::urlSpellings( url ) );
	}

	[[nodiscard]] bool hasSubscriptionValues() const override { return m_subscription.has_value(); }

	folly::coro::Task< std::optional< std::int64_t > > subscriptionLastRun() override
	{
		if ( !m_subscription ) co_return std::nullopt;

		co_return co_await db::subscriptionLastRun( m_db, *m_subscription );
	}

	folly::coro::Task< std::optional< std::string > > loadSubscriptionValue( std::string key ) override
	{
		co_return co_await db::subscriptionValue( m_db, *m_subscription, std::move( key ) );
	}

	folly::coro::Task<> storeSubscriptionValue(
		std::string key,
		std::string json,
		const std::optional< std::chrono::seconds > lifetime ) override
	{
		co_await db::storeSubscriptionValue( m_db, *m_subscription, std::move( key ), std::move( json ), lifetime );
	}

	folly::coro::Task< bool > eraseSubscriptionValue( std::string key ) override
	{
		co_return co_await db::eraseSubscriptionValue( m_db, *m_subscription, std::move( key ) );
	}

	folly::coro::Task< Json::Value > secrets( std::string hostname ) override
	{
		auto secrets { co_await db::findDownloaderSecrets( m_db, hostname ) };
		if ( m_authorization && m_authorization->enabled && hostname == m_authorization->hostname )
			secrets[ "access_token" ] = m_authorization->access_token;
		co_return secrets;
	}

	folly::coro::Task< std::vector< BrowserCookie > > browserCookies( std::string hostname ) override
	{
		return db::downloaderCookies( m_db, std::move( hostname ) );
	}

	folly::coro::Task<> storeBrowserCookies( std::vector< BrowserCookieUpdate > updates ) override
	{
		co_await db::updateDownloaderCookies( m_db, std::move( updates ) );
	}

	Json::Value options( const std::string_view parser ) override
	{
		Json::Value options { Json::objectValue };
		if ( m_authorization && parser == m_authorization->parser ) options[ "oauth" ] = m_authorization->enabled;
		return options;
	}

	std::optional< std::string > loadValue( const std::string& parser, const std::string& key ) override
	{
		const auto now { ServerParserValues::Clock::now() };
		const std::lock_guard lock { m_values->mutex };
		const auto found { m_values->entries.find( { parser, key } ) };
		if ( found == m_values->entries.end() ) return std::nullopt;

		auto& entry { found->second };
		if ( entry.expires <= now )
		{
			m_values->entries.erase( found );
			return std::nullopt;
		}

		entry.expires = now + entry.lifetime;
		return entry.value;
	}

	void storeValue(
		const std::string& parser,
		const std::string& key,
		std::string value,
		const std::chrono::seconds lifetime ) override
	{
		const std::lock_guard lock { m_values->mutex };
		m_values->entries.insert_or_assign(
			{ parser, key },
			ServerParserValues::Entry { std::move( value ), ServerParserValues::Clock::now() + lifetime, lifetime } );
	}

	bool eraseValue( const std::string& parser, const std::string& key ) override
	{
		const std::lock_guard lock { m_values->mutex };
		return m_values->entries.erase( { parser, key } ) != 0;
	}

	folly::coro::Task<> rememberReferer( const std::string& target, const std::string& referer )
	{
		auto parsed { parseHttpUrl( referer ) };
		if ( !parsed.get_username().empty() || !parsed.get_password().empty() )
			throw std::invalid_argument { "A stored referer cannot contain credentials" };

		parsed.set_hash( "" );
		const auto registry { helpers::urlClassRegistry() };
		const auto destination { helpers::identifyUrl( target, registry ) };
		const auto source { helpers::identifyUrl( parsed.get_href(), registry ) };
		if ( !destination || !source || source->url == destination->url )
			throw std::invalid_argument { "Invalid required referer" };

		const std::vector< helpers::CanonicalUrl > urls { *destination, *source };
		const std::vector< RecordID > no_records;
		co_await httpapi::mapRecordUrls( m_db, no_records, urls );

		db::DBBindings bindings;
		bindings.bind( destination->url );
		bindings.bind( source->url );
		co_await m_db
			.query(
				R"SQL(
					INSERT INTO url_referers (target_url_id, referer_url_id)
					SELECT target.url_id, source.url_id
					FROM urls AS target CROSS JOIN urls AS source
					WHERE target.url = $1 AND source.url = $2
					ON CONFLICT (target_url_id) DO UPDATE
					SET referer_url_id = EXCLUDED.referer_url_id
					WHERE url_referers.referer_url_id <> EXCLUDED.referer_url_id
				)SQL",
				std::move( bindings ) )
			.result();
	}

	folly::coro::Task<> follow( std::string url, Json::Value tags ) override
	{
		if ( co_await db::downloadSessionHasLinkedUrl( m_db, m_item, helpers::urlSpellings( url ) ) ) co_return;

		co_await m_follow( std::move( url ), std::move( tags ) );
	}

	folly::coro::Task<> learnHost( std::string parser, std::string origin, std::string url_class ) override
	{
		return db::saveLearnedDownloadHost(
			m_db, { std::move( parser ), std::move( origin ), std::move( url_class ) } );
	}

	folly::coro::Task< js::UrlLookupState > lookupUrl( std::string url ) override
	{
		co_return ( co_await inspectUrlImport( m_db, url ) ).lookup;
	}

	folly::coro::Task< std::shared_ptr< QueuedImport > > queueUrlImport( const UrlImport& job ) override
	{
		if ( job.required_referer ) co_await rememberReferer( job.request.url, *job.required_referer );

		if ( co_await db::downloadSessionHasLinkedUrl( m_db, m_item, helpers::urlSpellings( job.request.url ) ) )
		{
			if ( co_await reuseUrlImport( job.request.url, job.metadata, importPostTime( job.metadata ) ) )
				co_return QueuedImport::settled( { .state = ImportState::completed } );
		}

		Json::Value headers { Json::arrayValue };
		for ( const auto& [ name, value ] : job.request.headers )
		{
			Json::Value header { Json::arrayValue };
			header.append( name );
			header.append( value );
			headers.append( std::move( header ) );
		}

		Json::Value stored { Json::objectValue };
		stored[ "headers" ] = std::move( headers );
		stored[ "filename" ] = job.filename;
		stored[ "metadata" ] = job.metadata;
		co_return co_await m_queue_import( job.request.url, m_inherited_tags, std::move( stored ) );
	}

	folly::coro::Task< bool > reuseUrlImport(
		const std::string& url,
		const Json::Value& metadata,
		const std::optional< std::chrono::system_clock::time_point > posted_at ) override
	{
		const auto state { co_await inspectUrlImport( m_db, url ) };
		if ( !state.present_record ) co_return false;

		const auto outcome {
			co_await finishImport( *state.present_record, true, metadata, url, posted_at, posted_at )
		};
		if ( !outcome.metadata_error.empty() ) throw std::runtime_error { outcome.metadata_error };

		log::debug(
			"Skipping download {} for Session {}: Exists on disk as record {}", url, m_session, *state.present_record );
		co_return true;
	}

	folly::coro::Task< ImportOutcome > importFile( ParserImport file ) override
	{
		if ( !file.blob ) throw std::invalid_argument { "Import requires a Blob" };

		http::RequestBody upload {};
		auto chunks { file.blob->memoryChunks() };
		if ( chunks )
			upload = std::move( chunks );
		else
		{
			const auto size { static_cast< std::size_t >( file.blob->size() ) };
			auto source { co_await file.blob->openFile() };
			const auto hash {
				co_await filesystem::hashFile( static_cast< IOUring::NativeHandle >( source.fd() ), size )
			};
			upload = http::TemporaryUpload { std::move( source ), size, hash, file.filename };
		}

		auto body_e { httpapi::ImportBody::create( std::move( upload ) ) };
		if ( !body_e.has_value() ) throw std::runtime_error { body_e.error() };

		auto& body { body_e.value() };
		const auto hash { body.hash() };
		if ( const auto record { co_await db::findDownloadSessionRecordByHash( m_db, m_item, hash ) } )
		{
			co_return co_await finishImport(
				*record, true, std::move( file.metadata ), file.source_url, file.posted_at, file.sourceTime() );
		}

		auto imported_e { co_await imports::importFile(
			body.bytes(),
			body.descriptor(), hash, std::move( file.filename ),
			false,
			file.remote_mtime,
			m_db ) };
		if ( !imported_e.has_value() ) throw std::runtime_error { imported_e.error().message };

		const auto& imported { imported_e.value() };
		if ( imported.status == Failed ) throw std::runtime_error { "Downloaded file has an unrecognized MIME type" };

		if ( imported.status == Deleted ) throw PreviouslyDeletedFile {};

		co_return co_await finishImport(
			imported.record_id,
			imported.status == Exists,
			std::move( file.metadata ),
			file.source_url,
			file.posted_at,
			file.sourceTime() );
	}
};

static runtime::Task<> retryImportWrite( const RecordID record, auto write )
{
	constexpr int max_attempts = 3;
	for ( int attempt = 1;; ++attempt )
	{
		try
		{
			co_await write();
			co_return;
		}
		catch ( const db::DBQueryError& error )
		{
			const auto& detail { error.diagnostics() };
			// PostgreSQL also uses 57014 for explicit cancellation.
			const bool timeout { detail.sqlstate == "57014" && detail.message.contains( "statement timeout" ) };
			if ( attempt == max_attempts || ( !timeout && detail.sqlstate != "40001" && detail.sqlstate != "40P01" ) )
				throw;

			log::warn(
				"Retrying import for record {} after {} (attempt {} of {})",
				record,
				detail.message,
				attempt + 1,
				max_attempts );
		}
		co_await folly::coro::sleep( std::chrono::seconds { attempt } );
	}
}

static runtime::Task<> applyImportMetadata( db::DBContext& db, const db::ImportMetadata& data )
{
	// All writes are idempotent. Keep the payload until every step succeeds.
	co_await retryImportWrite(
		data.record,
		[ & ]() -> runtime::Task<>
		{
			co_await associateUrls( db, data.record, data.metadata, data.source_url, data.posted_us, data.source_us );
			co_await associateDomainTags( db, data.record, data.metadata[ "tags" ] );
			co_await associateAnnotations( db, data.record, data.metadata );
			if ( data.recommend )
				co_await db::addSubscriptionRecommendations(
					db, data.record, data.metadata[ "recommendedSubscriptions" ] );

			co_await db::completeImportMetadata( db, data.id );
		} );
}

runtime::Task<> resumeImportMetadata( db::DBContext& db, const SessionUrlID item )
{
	const auto pending { co_await db::pendingImportMetadata( db, item ) };
	if ( pending.empty() ) throw std::runtime_error { "Pending import metadata disappeared during recovery" };

	for ( const auto& data : pending )
	{
		auto path {
			co_await filesystem::findPresentRecordFilePath( db, data.record, filesystem::MissingRecordPolicy::keep )
		};
		if ( !path ) throw std::runtime_error { path.error() };
		if ( !*path ) throw std::runtime_error { std::format( "Imported record {} is missing", data.record ) };

		(void)co_await ( **path ).close();
		co_await applyImportMetadata( db, data );
	}
}

folly::coro::Task< ImportOutcome > ServerParserHost::finishImport(
	const RecordID record,
	const bool existing,
	Json::Value metadata,
	const std::string& source_url,
	const std::optional< std::chrono::system_clock::time_point > posted_at,
	const std::optional< std::chrono::system_clock::time_point > source_time )
{
	auto& tags { metadata[ "tags" ] };
	if ( m_inherited_tags.isObject() )
	{
		for ( const auto& domain : m_inherited_tags.getMemberNames() )
		{
			const auto& inherited { std::as_const( m_inherited_tags )[ domain ] };
			if ( !inherited.isArray() ) continue;

			for ( const auto& tag : inherited ) tags[ domain ].append( tag );
		}
	}

	db::ImportMetadata data {
		.id = 0,
		.record = record,
		.metadata = std::move( metadata ),
		.source_url = source_url,
		.posted_us = filesystem::toMicroseconds( posted_at ),
		.source_us = filesystem::toMicroseconds( source_time ),
		.recommend = m_recommends_subscriptions
	};
	bool linked {};
	co_await retryImportWrite(
		record,
		[ & ]() -> runtime::Task<>
		{
			const auto saved { co_await db::addDownloadSessionRecord( m_db, m_item, data, existing ) };
			data.id = saved.id;
			linked = saved.linked;
		} );

	if ( linked && m_subscription )
	{
		try
		{
			co_await m_record_linked( *m_subscription );
			httpapi::DownloaderStateFeed::global().publishSubscriptionRecord( m_session, *m_subscription, record );
		}
		catch ( const std::exception& error )
		{
			log::warn( "Could not publish subscription record {}: {}", record, error.what() );
		}
	}

	ImportOutcome outcome { .existing = existing || !linked, .record_id = record };
	try
	{
		co_await applyImportMetadata( m_db, data );
	}
	catch ( const std::exception& error )
	{
		outcome.metadata_error = std::format( "Import metadata for record {}: {}", record, error.what() );
	}
	co_return outcome;
}

std::shared_ptr< ServerParserValues > createServerParserValues()
{
	return std::make_shared< ServerParserValues >();
}

std::shared_ptr< ParserHost > createServerParserHost(
	db::DBContext& db,
	std::shared_ptr< ServerParserValues > values,
	const DownloadSessionID session,
	const SessionUrlID item,
	ServerParserFollow follow,
	ServerParserImport queue_import,
	Json::Value inherited_tags,
	const bool is_subscription,
	const bool recommends_subscriptions,
	const std::optional< SubscriptionID > subscription,
	ServerParserRecordLinked record_linked,
	ProgressObserver progress,
	std::shared_ptr< const ParserAuthorization > authorization )
{
	return std::make_shared< ServerParserHost >(
		db,
		std::move( values ),
		session,
		item,
		std::move( follow ),
		std::move( queue_import ),
		std::move( inherited_tags ),
		is_subscription,
		recommends_subscriptions,
		subscription,
		std::move( record_linked ),
		std::move( progress ),
		std::move( authorization ) );
}

} // namespace idhan::downloader
