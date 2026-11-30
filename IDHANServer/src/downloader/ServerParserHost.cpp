#include "ServerParserHost.hpp"

#include <map>
#include <mutex>
#include <stdexcept>
#include <utility>
#include <vector>

#include "db/downloaderSecrets.hpp"
#include "filesystem/hashFile.hpp"
#include "httpapi/ImportBody.hpp"
#include "httpapi/records.hpp"
#include "httpapi/tagHelpers.hpp"
#include "idhan/downloader/bindings/file/Blob.hpp"
#include "idhan/downloader/session/ParserHost.hpp"
#include "idhan/downloader/session/SessionRequests.hpp"
#include "import/ImportFile.hpp"
#include "splitTag.hpp"

namespace idhan::downloader
{

static runtime::Task<> associateUrls( db::DBContext& db, const RecordID record, const Json::Value& metadata )
{
	std::vector< std::string > urls;
	const auto append = [ &urls ]( const Json::Value& value )
	{
		if ( !value.isString() ) return;

		const auto url { parseHttpUrl( value.asString() ) };
		urls.emplace_back( url.get_href() );
	};

	const auto& associated { metadata[ "urls" ] };
	if ( associated.isArray() )
	{
		for ( const auto& entry : associated )
			if ( entry.isObject() ) append( entry[ "url" ] );
	}

	const auto& discovered { metadata[ "discoveredUrls" ] };
	if ( discovered.isArray() )
	{
		for ( const auto& entry : discovered ) append( entry );
	}

	co_await httpapi::mapRecordUrls( db, record, urls );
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

	auto ids_e { co_await httpapi::createTagsFromPairs( std::move( pairs ), db ) };
	if ( !ids_e.has_value() ) throw std::runtime_error { "Could not create downloaded file tags" };

	const auto& ids { *ids_e };
	db::DBBindings bindings;
	bindings.bind( domain );
	bindings.bind( record );
	bindings.bind( ids );
	co_await db
		.query(
			R"SQL(
			WITH domain AS (
				INSERT INTO tag_domains (domain_name)
				VALUES ($1)
				ON CONFLICT (domain_name) DO SELECT
				RETURNING tag_domain_id
			)
			INSERT INTO tag_mappings (record_id, tag_id, tag_domain_id)
			SELECT $2, tag_id, domain.tag_domain_id
			FROM domain CROSS JOIN UNNEST($3) AS tags(tag_id)
			ON CONFLICT DO NOTHING
		)SQL",
			std::move( bindings ) )
		.result();
}

class ServerParserHost final : public ParserHost
{
	using Clock = std::chrono::steady_clock;

	struct Entry
	{
		std::string value;
		Clock::time_point expires;
		std::chrono::seconds lifetime;
	};

	db::DBContext& m_db;
	std::mutex m_mutex;
	std::map< std::pair< std::string, std::string >, Entry > m_values;

  public:

	explicit ServerParserHost( db::DBContext& db ) : m_db( db ) {}

	[[nodiscard]] std::string userAgent() const override { return "IDHANDownloader"; }

	folly::coro::Task< Json::Value > secrets( std::string hostname ) override
	{
		return db::findDownloaderSecrets( m_db, std::move( hostname ) );
	}

	Json::Value options( std::string_view ) override { return Json::Value { Json::objectValue }; }

	std::optional< std::string > loadValue( const std::string& parser, const std::string& key ) override
	{
		const auto now { Clock::now() };
		const std::lock_guard lock { m_mutex };
		const auto found { m_values.find( { parser, key } ) };
		if ( found == m_values.end() ) return std::nullopt;

		auto& entry { found->second };
		if ( entry.expires <= now )
		{
			m_values.erase( found );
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
		const std::lock_guard lock { m_mutex };
		m_values.insert_or_assign( { parser, key }, Entry { std::move( value ), Clock::now() + lifetime, lifetime } );
	}

	bool eraseValue( const std::string& parser, const std::string& key ) override
	{
		const std::lock_guard lock { m_mutex };
		return m_values.erase( { parser, key } ) != 0;
	}

	folly::coro::Task<> follow( std::string, Json::Value ) override
	{
		throw std::logic_error { "A download session is required to follow a URL" };
		co_return;
	}

	folly::coro::Task<> learnHost( std::string, std::string, std::string ) override { co_return; }

	folly::coro::Task< js::UrlLookupState > lookupUrl( std::string ) override { co_return js::UrlLookupState {}; }

	folly::coro::Task< ImportOutcome > importFile( ParserImport file ) override
	{
		if ( !file.blob ) throw std::invalid_argument { "Import requires a Blob" };

		const auto size { static_cast< std::size_t >( file.blob->size() ) };
		auto source { co_await file.blob->openFile() };
		const auto hash { co_await filesystem::hashFile( static_cast< IOUring::NativeHandle >( source.fd() ), size ) };
		auto body_e {
			httpapi::ImportBody::create( http::TemporaryUpload { std::move( source ), size, hash, file.filename } )
		};
		if ( !body_e.has_value() ) throw std::runtime_error { body_e.error() };

		auto& body { body_e.value() };
		auto imported_e { co_await imports::importFile(
			body.bytes(), body.descriptor(), hash, std::move( file.filename ), false, m_db ) };
		if ( !imported_e.has_value() ) throw std::runtime_error { imported_e.error().message };

		const auto& imported { imported_e.value() };
		if ( imported.status == Failed ) throw std::runtime_error { "Downloaded file has an unrecognized MIME type" };

		if ( imported.status == Deleted ) throw std::runtime_error { "Downloaded file was previously deleted" };

		co_await associateUrls( m_db, imported.record_id, file.metadata );
		const auto& tags { std::as_const( file.metadata )[ "tags" ] };
		if ( tags.isArray() ) co_await associateTags( m_db, imported.record_id, "downloader tags", tags );

		if ( tags.isObject() )
		{
			for ( const auto& domain : tags.getMemberNames() )
				co_await associateTags( m_db, imported.record_id, domain, tags[ domain ] );
		}

		co_return ImportOutcome { .existing = imported.status == Exists, .record_id = imported.record_id };
	}
};

std::shared_ptr< ParserHost > createServerParserHost( db::DBContext& db )
{
	return std::make_shared< ServerParserHost >( db );
}

} // namespace idhan::downloader
