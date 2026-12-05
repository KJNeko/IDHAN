#include "downloadSessions.hpp"

#include <algorithm>
#include <memory>
#include <stdexcept>
#include <utility>

#include "idhan/db/DBContext.hpp"

namespace idhan::db
{

runtime::Task< std::vector< LearnedDownloadHost > > learnedDownloadHosts( DBContext& db )
{
	const auto rows {
		co_await db
			.query(
				"SELECT parser_id, origin, url_class_id FROM downloader_learned_hosts ORDER BY origin, url_class_id, parser_id" )
			.rows< std::string, std::string, std::string >()
	};
	std::vector< LearnedDownloadHost > hosts;
	hosts.reserve( rows.size() );
	for ( const auto& [ parser, origin, url_class ] : rows ) hosts.push_back( { parser, origin, url_class } );

	co_return hosts;
}

runtime::Task<> saveLearnedDownloadHost( DBContext& db, LearnedDownloadHost host )
{
	DBBindings bindings;
	bindings.bind( host.parser );
	bindings.bind( host.origin );
	bindings.bind( host.url_class );
	co_await db
		.query(
			R"SQL(
		INSERT INTO downloader_learned_hosts (parser_id, origin, url_class_id)
		VALUES ($1, $2, $3)
		ON CONFLICT DO NOTHING
	)SQL",
			std::move( bindings ) )
		.result();
}

static Json::Value storeGenerator( const downloader::GeneratorInvocation& invocation )
{
	Json::Value parameters { Json::objectValue };
	for ( const auto& [ name, value ] : invocation.params ) parameters[ name ] = value;

	Json::Value generator { Json::objectValue };
	generator[ "parser" ] = invocation.parser;
	generator[ "generator" ] = invocation.generator;
	generator[ "origin" ] = invocation.origin;
	generator[ "params" ] = std::move( parameters );
	return generator;
}

static Json::Value parseStoredJson( Json::CharReader& reader, const std::string& text )
{
	Json::Value value;
	if ( !reader.parse( text.data(), text.data() + text.size(), &value, nullptr ) )
		throw std::runtime_error { "Invalid stored download work JSON" };

	return value;
}

static downloader::GeneratorInvocation readGenerator( const Json::Value& generator )
{
	if ( !generator.isObject() ) throw std::runtime_error { "Invalid stored generator invocation" };

	const auto& parser { generator[ "parser" ] };
	const auto& name { generator[ "generator" ] };
	const auto& origin { generator[ "origin" ] };
	const auto& parameters { generator[ "params" ] };
	if ( !parser.isString() || !name.isString() || !origin.isString() || !parameters.isObject() )
		throw std::runtime_error { "Invalid stored generator invocation" };

	URLCaptures params;
	for ( auto field = parameters.begin(); field != parameters.end(); ++field )
	{
		if ( !field->isString() ) throw std::runtime_error { "Invalid stored generator parameter" };

		params.emplace( field.name(), field->asString() );
	}

	return { parser.asString(), name.asString(), origin.asString(), std::move( params ) };
}

runtime::Task< std::vector< PendingDownloadWork > > insertDownloadSessionWork(
	DBTransaction& transaction,
	const DownloadSessionID id,
	DownloadSessionWork work )
{
	Json::Value inputs { Json::arrayValue };
	for ( const auto& url : work.urls )
	{
		Json::Value input { Json::objectValue };
		input[ "url" ] = url;
		inputs.append( std::move( input ) );
	}

	for ( const auto& generator : work.generators )
	{
		Json::Value input { Json::objectValue };
		input[ "generator" ] = storeGenerator( generator );
		inputs.append( std::move( input ) );
	}

	DBBindings bindings;
	bindings.bind( id );
	bindings.bind( Json::writeString( Json::StreamWriterBuilder {}, inputs ) );
	const auto rows {
		co_await transaction
			.query(
				R"SQL(
				WITH inserted AS (
					INSERT INTO session_urls_status (session_id, url, generator_invocation)
					SELECT $1, input->>'url', input->'generator'
					FROM jsonb_array_elements($2::jsonb) WITH ORDINALITY AS entries(input, position)
					ORDER BY position
					RETURNING session_url_id
				)
				SELECT session_url_id FROM inserted ORDER BY session_url_id
			)SQL",
				std::move( bindings ) )
			.rows< SessionUrlID >()
	};
	std::vector< PendingDownloadWork > pending;
	pending.reserve( rows.size() );
	for ( auto& url : work.urls )
	{
		const auto [ entry ] { rows.row( pending.size() ) };
		pending.push_back( { id, entry, std::move( url ), {}, {} } );
	}

	for ( auto& generator : work.generators )
	{
		const auto [ entry ] { rows.row( pending.size() ) };
		pending.push_back( { id, entry, {}, {}, {}, std::move( generator ) } );
	}

	co_return pending;
}

runtime::Task< DownloadSessionID > createDownloadSession( DBContext& db, std::optional< std::string > name )
{
	DBBindings bindings;
	bindings.bind( name );
	const auto sessions {
		co_await db
			.query(
				R"SQL(
				INSERT INTO download_sessions (session_id, name)
				SELECT id, COALESCE($1, 'Download session #' || id)
				FROM nextval(pg_get_serial_sequence('download_sessions', 'session_id')::regclass) AS ids(id)
				RETURNING session_id
			)SQL",
				std::move( bindings ) )
			.rows< DownloadSessionID >()
	};
	const auto [ id ] { sessions.row( 0 ) };
	co_return id;
}

runtime::Task< std::optional< std::vector< PendingDownloadWork > > > addDownloadSessionWork(
	DBContext& db,
	const DownloadSessionID id,
	DownloadSessionWork work )
{
	auto transaction { co_await db.transaction() };
	DBBindings bindings;
	bindings.bind( id );
	const auto sessions {
		co_await transaction
			.query(
				"SELECT session_id FROM download_sessions WHERE session_id = $1 AND NOT subscription FOR KEY SHARE",
				std::move( bindings ) )
			.rows< DownloadSessionID >()
	};
	if ( sessions.empty() ) co_return std::nullopt;

	auto pending { co_await insertDownloadSessionWork( transaction, id, std::move( work ) ) };
	co_await transaction.commit();
	co_return std::move( pending );
}

template < typename Connection >
static runtime::Task< std::vector< DownloadSessionStatus > > readSessionStatus(
	Connection& db,
	const std::optional< DownloadSessionID > id,
	const bool show_subs )
{
	DBBindings bindings;
	bindings.bind( id );
	bindings.bind( show_subs );
	const auto rows {
		co_await db
			.query(
				R"SQL(
				SELECT sessions.session_id, sessions.name, sessions.subscription,
				       count(*) FILTER (WHERE work.status = 'pending'),
				       count(*) FILTER (WHERE work.status = 'active'),
				       count(*) FILTER (WHERE work.status = 'completed'),
				       count(*) FILTER (WHERE work.status = 'failed_error'),
				       count(*) FILTER (WHERE work.status = 'canceled')
				FROM download_sessions AS sessions
				LEFT JOIN session_urls_status AS work ON work.session_id = sessions.session_id
				WHERE ($1::integer IS NULL OR sessions.session_id = $1)
				  AND ($2::boolean OR NOT sessions.subscription)
				GROUP BY sessions.session_id
				ORDER BY sessions.session_id
			)SQL",
				std::move( bindings ) )
			.template rows<
				DownloadSessionID,
				std::string,
				bool,
				std::int64_t,
				std::int64_t,
				std::int64_t,
				std::int64_t,
				std::int64_t >()
	};
	std::vector< DownloadSessionStatus > sessions;
	sessions.reserve( rows.size() );
	for ( const auto& [ session, name, subscription, pending, running, completed, failed, canceled ] : rows )
		sessions.push_back( { session, name, subscription, pending, running, completed, failed, canceled } );

	co_return sessions;
}

runtime::Task< std::vector< DownloadSessionStatus > > downloadSessionStatus( DBContext& db, const bool show_subs )
{
	co_return co_await readSessionStatus( db, std::nullopt, show_subs );
}

runtime::Task< std::optional< DownloadSessionDetails > > downloadSessionDetails(
	DBContext& db,
	const DownloadSessionID id,
	const bool show_urls )
{
	if ( !show_urls )
	{
		auto sessions { co_await readSessionStatus( db, id, true ) };
		if ( sessions.empty() ) co_return std::nullopt;

		co_return DownloadSessionDetails { std::move( sessions.front() ), std::nullopt };
	}

	auto transaction { co_await db.transaction() };
	co_await transaction.query( "SET TRANSACTION ISOLATION LEVEL REPEATABLE READ, READ ONLY" ).result();
	auto sessions { co_await readSessionStatus( transaction, id, true ) };
	if ( sessions.empty() ) co_return std::nullopt;

	DBBindings bindings;
	bindings.bind( id );
	const auto rows {
		co_await transaction
			.query(
				R"SQL(
				SELECT work.session_url_id, parent_id, status::text,
				       floor(extract(epoch FROM created_at))::bigint,
				       floor(extract(epoch FROM finished_at))::bigint,
				       error_message, url,
				       COALESCE((
				           SELECT jsonb_object_agg(domain, COALESCE(file_tags.value, '[]') || COALESCE(inherited.value, '[]'))
				           FROM jsonb_each(NULLIF(work.url_import #> '{metadata,tags}', 'null')) AS file_tags(domain, value)
				           FULL JOIN jsonb_each(work.tags) AS inherited(domain, value) USING (domain)
				       ), work.tags)::text,
				       generator_invocation::text
				FROM session_urls_status AS work
				WHERE session_id = $1
				ORDER BY session_url_id
			)SQL",
				std::move( bindings ) )
			.rows<
				SessionUrlID,
				std::optional< SessionUrlID >,
				std::string,
				std::int64_t,
				std::optional< std::int64_t >,
				std::optional< std::string >,
				std::optional< std::string >,
				std::optional< std::string >,
				std::optional< std::string > >()
	};

	std::vector< DownloadSessionWorkStatus > work;
	work.reserve( rows.size() );
	for ( const auto& [ entry, parent, status, created, finished, error, url, tags, generator ] : rows )
		work.push_back( { entry, parent, status, created, finished, error, url, tags, generator } );

	DBBindings record_bindings;
	record_bindings.bind( id );
	const auto records {
		co_await transaction
			.query(
				R"SQL(
				SELECT result.session_url_id, result.record_id,
				       floor(extract(epoch FROM coalesce(result.imported_time, file.cluster_store_time)))::bigint,
				       result.existing
				FROM session_url_records AS result
				JOIN session_urls_status AS work USING (session_url_id)
				LEFT JOIN file_info AS file ON file.record_id = result.record_id
				WHERE work.session_id = $1
				ORDER BY result.session_url_id, result.record_id
			)SQL",
				std::move( record_bindings ) )
			.rows< SessionUrlID, RecordID, std::optional< std::int64_t >, std::optional< bool > >()
	};
	co_await transaction.commit();

	for ( const auto& [ item, record, imported_time, existing ] : records )
	{
		const auto entry { std::ranges::lower_bound( work, item, {}, &DownloadSessionWorkStatus::id ) };
		entry->record_ids.push_back( { record, imported_time, existing } );
	}

	co_return DownloadSessionDetails { std::move( sessions.front() ), std::move( work ) };
}

runtime::Task< std::vector< PendingDownloadWork > > restoreDownloadWork( DBContext& db )
{
	auto transaction { co_await db.transaction() };
	co_await transaction.query( "UPDATE session_urls_status SET status = 'pending' WHERE status = 'active'" ).result();

	const auto rows {
		co_await transaction
			.query( R"SQL(
			SELECT session_id, session_url_id, url, parent_id, tags::text, generator_invocation::text, url_import::text,
			       subscriptions.subscription_id
			FROM session_urls_status
			LEFT JOIN subscriptions USING (session_id)
			WHERE status = 'pending'
			ORDER BY session_id, session_url_id
		)SQL" )
			.rows<
				DownloadSessionID,
				SessionUrlID,
				std::optional< std::string >,
				std::optional< SessionUrlID >,
				std::optional< std::string >,
				std::optional< std::string >,
				std::optional< std::string >,
				std::optional< SubscriptionID > >()
	};
	const std::unique_ptr< Json::CharReader > reader { Json::CharReaderBuilder {}.newCharReader() };
	std::vector< PendingDownloadWork > work;
	work.reserve( rows.size() );
	for ( const auto& [ session, id, url, parent, stored_tags, stored_generator, stored_import, subscription ] : rows )
	{
		Json::Value tags;
		if ( stored_tags ) tags = parseStoredJson( *reader, *stored_tags );

		std::optional< downloader::GeneratorInvocation > generator;
		if ( stored_generator ) generator = readGenerator( parseStoredJson( *reader, *stored_generator ) );

		Json::Value url_import;
		if ( stored_import ) url_import = parseStoredJson( *reader, *stored_import );

		work.push_back(
			{ session,
			  id,
			  url.value_or( "" ),
			  parent,
			  std::move( tags ),
			  std::move( generator ),
			  std::move( url_import ),
			  subscription } );
	}

	co_await transaction.commit();
	co_return work;
}

runtime::Task< bool > startDownloadWork( DBContext& db, const DownloadSessionID session, const SessionUrlID id )
{
	DBBindings bindings;
	bindings.bind( session );
	bindings.bind( id );
	const auto rows {
		co_await db
			.query(
				R"SQL(
				UPDATE session_urls_status
				SET status = 'active'
				WHERE session_id = $1 AND session_url_id = $2 AND status = 'pending'
				RETURNING session_url_id
			)SQL",
				std::move( bindings ) )
			.rows< SessionUrlID >()
	};
	co_return !rows.empty();
}

runtime::Task< std::optional< PendingDownloadWork > > addFollowedDownloadUrl(
	DBContext& db,
	const DownloadSessionID session,
	const SessionUrlID parent,
	std::string url,
	Json::Value tags,
	Json::Value url_import )
{
	DBBindings bindings;
	bindings.bind( session );
	bindings.bind( parent );
	bindings.bind( url );
	bindings.bind(
		tags.isNull() ? std::nullopt : std::optional { Json::writeString( Json::StreamWriterBuilder {}, tags ) } );
	bindings.bind(
		url_import.isNull() ?
			std::nullopt :
			std::optional { Json::writeString( Json::StreamWriterBuilder {}, url_import ) } );
	const auto rows {
		co_await db
			.query(
				R"SQL(
				WITH parent AS (
					SELECT session_id, session_url_id
					FROM session_urls_status
					WHERE session_id = $1 AND session_url_id = $2 AND status = 'active'
				), inserted AS (
					INSERT INTO session_urls_status (session_id, parent_id, url, tags, url_import)
					SELECT session_id, session_url_id, $3, $4::jsonb, $5::jsonb FROM parent
					ON CONFLICT (parent_id, md5(url), md5(url_import::text)) WHERE url_import IS NOT NULL DO NOTHING
					RETURNING session_url_id
				)
				SELECT inserted.session_url_id FROM parent LEFT JOIN inserted ON true
			)SQL",
				std::move( bindings ) )
			.rows< std::optional< SessionUrlID > >()
	};
	if ( rows.empty() ) throw std::runtime_error { "The parent download URL is no longer active" };

	const auto [ id ] { rows.row( 0 ) };
	if ( !id ) co_return std::nullopt;

	co_return PendingDownloadWork {
		session, *id, std::move( url ), parent, std::move( tags ), std::nullopt, std::move( url_import )
	};
}

runtime::Task< std::expected< PendingDownloadWork, RetryDownloadUrlError > > retryDownloadUrl(
	DBContext& db,
	const DownloadSessionID session,
	const SessionUrlID id )
{
	auto transaction { co_await db.transaction() };
	DBBindings bindings;
	bindings.bind( session );
	bindings.bind( id );
	const auto rows {
		co_await transaction
			.query(
				R"SQL(
				SELECT url, parent_id, tags::text, url_import::text, status = 'failed_error'
				FROM session_urls_status
				WHERE session_id = $1 AND session_url_id = $2 AND url IS NOT NULL
				  AND EXISTS (SELECT 1 FROM download_sessions WHERE session_id = $1 AND NOT subscription)
				FOR UPDATE
			)SQL",
				bindings )
			.rows<
				std::string,
				std::optional< SessionUrlID >,
				std::optional< std::string >,
				std::optional< std::string >,
				bool >()
	};
	if ( rows.empty() ) co_return std::unexpected { RetryDownloadUrlError::missing_url };

	auto [ url, parent, stored_tags, stored_import, failed ] { rows.row( 0 ) };
	if ( !failed ) co_return std::unexpected { RetryDownloadUrlError::not_failed };

	const std::unique_ptr< Json::CharReader > reader { Json::CharReaderBuilder {}.newCharReader() };
	Json::Value tags;
	if ( stored_tags ) tags = parseStoredJson( *reader, *stored_tags );

	Json::Value url_import;
	if ( stored_import ) url_import = parseStoredJson( *reader, *stored_import );

	co_await transaction
		.query(
			R"SQL(
				UPDATE session_urls_status
				SET status = 'pending', finished_at = NULL, error_message = NULL
				WHERE session_id = $1 AND session_url_id = $2
			)SQL",
			std::move( bindings ) )
		.result();
	co_await transaction.commit();
	co_return PendingDownloadWork {
		session, id, std::move( url ), parent, std::move( tags ), std::nullopt, std::move( url_import )
	};
}

runtime::Task<> requeueDownloadWork( DBContext& db, const DownloadSessionID session, const SessionUrlID id )
{
	DBBindings bindings;
	bindings.bind( session );
	bindings.bind( id );
	co_await db
		.query(
			R"SQL(
				UPDATE session_urls_status SET status = 'pending'
				WHERE session_id = $1 AND session_url_id = $2 AND status = 'active'
			)SQL",
			std::move( bindings ) )
		.result();
}

runtime::Task<> addDownloadSessionRecord(
	DBContext& db,
	const SessionUrlID item,
	const RecordID record,
	const bool existing )
{
	DBBindings bindings;
	bindings.bind( item );
	bindings.bind( record );
	bindings.bind( existing );
	co_await db
		.query(
			R"SQL(
				INSERT INTO session_url_records (session_url_id, record_id, imported_time, existing)
				VALUES ($1, $2, (SELECT cluster_store_time FROM file_info WHERE record_id = $2), $3)
				ON CONFLICT (session_url_id, record_id) DO NOTHING
			)SQL",
			std::move( bindings ) )
		.result();
}

runtime::Task<> finishDownloadWork(
	DBContext& db,
	const DownloadSessionID session,
	const SessionUrlID id,
	std::optional< std::string > error )
{
	DBBindings bindings;
	bindings.bind( session );
	bindings.bind( id );
	bindings.bind( error );
	co_await db
		.query(
			R"SQL(
				UPDATE session_urls_status
				SET status = (CASE WHEN $3::text IS NULL THEN 'completed' ELSE 'failed_error' END)::session_url_status,
				    finished_at = now(), error_message = $3
				WHERE session_id = $1 AND session_url_id = $2 AND status IN ('pending', 'active')
			)SQL",
			std::move( bindings ) )
		.result();
}

} // namespace idhan::db
