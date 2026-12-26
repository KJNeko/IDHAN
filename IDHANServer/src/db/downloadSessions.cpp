#include "downloadSessions.hpp"

#include <memory>
#include <stdexcept>
#include <utility>

#include "idhan/db/DBContext.hpp"
#include "idhan/downloader/SensitiveQuery.hpp"
#include "urls/UrlNormalization.hpp"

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
		if ( auto canonical { helpers::canonicalizeUrl( url ) }; canonical )
			input[ "canonical_url" ] = std::move( *canonical );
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
				-- Allocate IDs in submission order and use them to attach generator payloads.
				WITH work_items AS MATERIALIZED (
					SELECT nextval(pg_get_serial_sequence('session_urls_status', 'session_url_id')::regclass)::integer
					           AS session_url_id,
					       input, position
					FROM jsonb_array_elements($2::jsonb) WITH ORDINALITY AS entries(input, position)
					ORDER BY position
				), inserted AS (
					INSERT INTO session_urls_status (session_url_id, session_id, url, url_id)
					SELECT work_items.session_url_id, $1, input->>'url', COALESCE(canonical.url_id, original.url_id)
					FROM work_items
					LEFT JOIN urls AS canonical ON canonical.url = input->>'canonical_url'
					LEFT JOIN urls AS original ON original.url = input->>'url'
					RETURNING session_url_id
				), invocations AS (
					INSERT INTO session_generator_invocation (session_url_id, payload)
					SELECT session_url_id, input->'generator'
					FROM inserted JOIN work_items USING (session_url_id)
					WHERE input ? 'generator'
				)
				SELECT inserted.session_url_id
				FROM inserted JOIN work_items USING (session_url_id)
				ORDER BY work_items.position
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

template < typename Connection >
static runtime::Task< DownloadSessionID > insertDownloadSession(
	Connection& db,
	const std::optional< std::string >& name )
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
			.template rows< DownloadSessionID >()
	};
	const auto [ id ] { sessions.row( 0 ) };
	co_return id;
}

runtime::Task< DownloadSessionID > createDownloadSession( DBContext& db, std::optional< std::string > name )
{
	co_return co_await insertDownloadSession( db, name );
}

runtime::Task< std::vector< PendingDownloadWork > > createDownloadSessionWithWork(
	DBContext& db,
	DownloadSessionWork work )
{
	auto transaction { co_await db.transaction() };
	const auto id { co_await insertDownloadSession( transaction, std::nullopt ) };
	auto pending { co_await insertDownloadSessionWork( transaction, id, std::move( work ) ) };
	co_await transaction.commit();
	co_return std::move( pending );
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
	const bool show_subs,
	std::optional< std::vector< DownloadSessionID > > affected = std::nullopt )
{
	DBBindings bindings;
	bindings.bind( id );
	bindings.bind( show_subs );
	bindings.bind( std::move( affected ) );
	const auto rows {
		co_await db
			.query(
				R"SQL(
				SELECT sessions.session_id, sessions.name, sessions.subscription,
				       count(*) FILTER (WHERE work.status = 'pending'),
				       count(*) FILTER (WHERE work.status = 'active'),
				       count(*) FILTER (WHERE work.status = 'completed'),
				       count(*) FILTER (WHERE work.status = 'failed_error'),
				       count(*) FILTER (WHERE work.status = 'canceled'),
				       count(*) FILTER (WHERE work.status IN ('skipped', 'skipped_unparsable')),
				       count(*) FILTER (WHERE work.status = 'unavailable'),
				       count(*) FILTER (WHERE work.status = 'failed_error' AND NOT work.error_silenced)
				FROM download_sessions AS sessions
				LEFT JOIN session_urls_status AS work ON work.session_id = sessions.session_id
				WHERE ($1::integer IS NULL OR sessions.session_id = $1)
				  AND ($2::boolean OR NOT sessions.subscription)
					  AND ($3::integer[] IS NULL OR sessions.session_id = ANY ($3))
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
				std::int64_t,
				std::int64_t,
				std::int64_t,
				std::int64_t >()
	};
	std::vector< DownloadSessionStatus > sessions;
	sessions.reserve( rows.size() );
	for (
		const auto& [ session, name, subscription, pending, running, completed, failed, canceled, skipped, unavailable, unresolved ] :
		rows )
		sessions.push_back(
			{ session,
			  name,
			  subscription,
			  pending,
			  running,
			  completed,
			  failed,
			  canceled,
			  skipped,
			  unavailable,
			  unresolved } );

	co_return sessions;
}

runtime::Task< std::vector< DownloadSessionStatus > > downloadSessionStatus( DBContext& db, const bool show_subs )
{
	co_return co_await readSessionStatus( db, std::nullopt, show_subs );
}

runtime::Task< std::vector< DownloadSessionStatus > > downloadSessionStatuses(
	DBContext& db,
	std::vector< DownloadSessionID > ids )
{
	co_return co_await readSessionStatus( db, std::nullopt, true, std::move( ids ) );
}

static runtime::Task< std::vector< DownloadSessionWorkStatus > > readDownloadSessionWork(
	DBTransaction& transaction,
	const DownloadSessionID id,
	const std::optional< std::vector< SessionUrlID > >& filter )
{
	DBBindings bindings;
	bindings.bind( id );
	bindings.bind( filter );
	const auto rows {
		co_await transaction
			.query(
				R"SQL(
				SELECT work.session_url_id, parent_id, status::text,
				       floor(extract(epoch FROM created_at))::bigint,
				       floor(extract(epoch FROM finished_at))::bigint,
				       error_message, unavailable_reason, url,
				       COALESCE((
				           SELECT jsonb_object_agg(domain, COALESCE(file_tags.value, '[]') || COALESCE(inherited.value, '[]'))
				           FROM jsonb_each(NULLIF(queued_import.payload #> '{metadata,tags}', 'null')) AS file_tags(domain, value)
				           FULL JOIN jsonb_each(work.tags) AS inherited(domain, value) USING (domain)
				       ), work.tags)::text,
				       generator.payload::text, work.error_silenced
				FROM session_urls_status AS work
				LEFT JOIN session_url_import AS queued_import USING (session_url_id)
				LEFT JOIN session_generator_invocation AS generator USING (session_url_id)
				WHERE session_id = $1 AND ($2::integer[] IS NULL OR work.session_url_id = ANY ($2))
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
				std::optional< std::string >,
				std::optional< std::string >,
				bool >()
	};

	std::vector< DownloadSessionWorkStatus > work;
	work.reserve( rows.size() );
	for ( const auto& [ entry, parent, status, created, finished, error, reason, url, tags, generator, silenced ] :
	      rows )
		work.push_back( { entry, parent, status, created, finished, error, reason, url, tags, generator, silenced } );

	if ( work.empty() ) co_return work;

	DBBindings record_bindings;
	record_bindings.bind( id );
	record_bindings.bind( filter );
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
				WHERE work.session_id = $1 AND ($2::integer[] IS NULL OR result.session_url_id = ANY ($2))
				ORDER BY result.session_url_id, result.record_id
			)SQL",
				std::move( record_bindings ) )
			.rows< SessionUrlID, RecordID, std::optional< std::int64_t >, std::optional< bool > >()
	};

	// Both queries use the same snapshot and order by session_url_id.
	auto entry { work.begin() };
	for ( const auto& [ item, record, imported_time, existing ] : records )
	{
		while ( entry != work.end() && entry->id < item ) ++entry;
		if ( entry == work.end() || entry->id != item )
			throw std::runtime_error { "Download record has no matching session work item" };

		entry->record_ids.push_back( { record, imported_time, existing } );
	}

	co_return work;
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

	auto work { co_await readDownloadSessionWork( transaction, id, std::nullopt ) };
	co_await transaction.commit();
	co_return DownloadSessionDetails { std::move( sessions.front() ), std::move( work ) };
}

runtime::Task< std::vector< DownloadSessionWorkStatus > > downloadSessionItems(
	DBContext& db,
	const DownloadSessionID session,
	std::optional< std::vector< SessionUrlID > > ids )
{
	auto transaction { co_await db.transaction() };
	co_await transaction.query( "SET TRANSACTION ISOLATION LEVEL REPEATABLE READ, READ ONLY" ).result();
	auto work { co_await readDownloadSessionWork( transaction, session, std::move( ids ) ) };
	co_await transaction.commit();
	co_return work;
}

runtime::Task< std::optional< DownloadSessionWorkStatus > > downloadSessionItem(
	DBContext& db,
	const DownloadSessionID session,
	const SessionUrlID item )
{
	std::vector< SessionUrlID > ids { item };
	auto work { co_await downloadSessionItems( db, session, std::move( ids ) ) };
	if ( work.empty() ) co_return std::nullopt;

	co_return std::move( work.front() );
}

runtime::Task< std::optional< std::vector< DownloadSessionUrl > > > downloadSessionUrls(
	DBContext& db,
	const DownloadSessionID id )
{
	DBBindings bindings;
	bindings.bind( id );
	const auto rows {
		co_await db
			.query(
				R"SQL(
				SELECT work.session_url_id, work.url
				FROM download_sessions AS session
				LEFT JOIN session_urls_status AS work
				    ON work.session_id = session.session_id AND work.url IS NOT NULL
				WHERE session.session_id = $1
				ORDER BY work.session_url_id
				)SQL",
				std::move( bindings ) )
			.rows< std::optional< SessionUrlID >, std::optional< std::string > >()
	};
	if ( rows.empty() ) co_return std::nullopt;

	std::vector< DownloadSessionUrl > urls;
	urls.reserve( rows.size() );
	for ( auto [ item, url ] : rows )
	{
		if ( item && url ) urls.push_back( { *item, std::move( *url ) } );
	}

	co_return urls;
}

runtime::Task< std::optional< std::vector< DownloadSessionError > > > downloadSessionErrors(
	DBContext& db,
	const DownloadSessionID id )
{
	DBBindings bindings;
	bindings.bind( id );
	const auto rows {
		co_await db
			.query(
				R"SQL(
				SELECT work.session_url_id, work.url, work.error_message, COALESCE(work.error_silenced, false)
				FROM download_sessions AS session
				LEFT JOIN session_urls_status AS work
				    ON work.session_id = session.session_id AND work.status = 'failed_error'
				WHERE session.session_id = $1
				ORDER BY work.session_url_id
				)SQL",
				std::move( bindings ) )
			.rows< std::optional< SessionUrlID >, std::optional< std::string >, std::optional< std::string >, bool >()
	};
	if ( rows.empty() ) co_return std::nullopt;

	std::vector< DownloadSessionError > errors;
	errors.reserve( rows.size() );
	for ( auto [ item, url, error, silenced ] : rows )
	{
		if ( item ) errors.push_back( { *item, std::move( url ), std::move( error ), silenced } );
	}

	co_return errors;
}

runtime::Task< bool > setDownloadErrorSilenced(
	DBContext& db,
	const DownloadSessionID session,
	const SessionUrlID item,
	const bool silenced )
{
	DBBindings bindings;
	bindings.bind( session );
	bindings.bind( item );
	bindings.bind( silenced );
	const auto rows {
		co_await db
			.query(
				"UPDATE session_urls_status SET error_silenced = $3 "
				"WHERE session_id = $1 AND session_url_id = $2 AND status = 'failed_error' "
				"RETURNING session_url_id",
				std::move( bindings ) )
			.rows< SessionUrlID >()
	};
	co_return !rows.empty();
}

runtime::Task< std::vector< PendingDownloadWork > > restoreDownloadWork( DBContext& db )
{
	auto transaction { co_await db.transaction() };
	co_await transaction.query( "UPDATE session_urls_status SET status = 'pending' WHERE status = 'active'" ).result();

	const auto rows {
		co_await transaction
			.query( R"SQL(
			SELECT work.session_id, work.session_url_id, work.url, work.parent_id,
			       work.tags::text, generator.payload::text, queued_import.payload::text,
			       s.subscription_id, COALESCE(s.initial_sync_complete, false),
			       CASE WHEN s.last_finished_at IS NULL OR s.last_finished_at < run.created_at THEN run.session_url_id END
			FROM session_urls_status AS work
			LEFT JOIN session_url_import AS queued_import USING (session_url_id)
			LEFT JOIN session_generator_invocation AS generator USING (session_url_id)
			LEFT JOIN subscriptions AS s ON s.session_id = work.session_id
			LEFT JOIN session_urls_status AS run ON run.session_url_id = work.root_id AND s.session_id = run.session_id
			WHERE work.status = 'pending'
			ORDER BY work.session_id, work.session_url_id
		)SQL" )
			.rows<
				DownloadSessionID,
				SessionUrlID,
				std::optional< std::string >,
				std::optional< SessionUrlID >,
				std::optional< std::string >,
				std::optional< std::string >,
				std::optional< std::string >,
				std::optional< SubscriptionID >,
				bool,
				std::optional< SessionUrlID > >()
	};
	const std::unique_ptr< Json::CharReader > reader { Json::CharReaderBuilder {}.newCharReader() };
	std::vector< PendingDownloadWork > work;
	work.reserve( rows.size() );
	for (
		const auto& [ session, id, url, parent, stored_tags, stored_generator, stored_import, subscription, synced, root ] :
		rows )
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
			  subscription,
			  synced,
			  root } );
	}

	co_await transaction.commit();
	co_return work;
}

runtime::Task< DownloadWorkStart > startDownloadWork(
	DBContext& db,
	const DownloadSessionID session,
	const SessionUrlID id,
	std::vector< std::string > spellings )
{
	DBBindings bindings;
	bindings.bind( session );
	bindings.bind( id );
	bindings.bind( std::move( spellings ) );
	const auto rows {
		co_await db
			.query(
				R"SQL(
				UPDATE session_urls_status AS work
				SET status = (CASE WHEN NOT seen.resume_metadata AND seen.earlier AND work.parent_id IS NOT NULL THEN 'skipped'
				                   ELSE 'active' END)::session_url_status,
				    finished_at = CASE WHEN NOT seen.resume_metadata AND seen.earlier AND work.parent_id IS NOT NULL THEN now()
				                       ELSE work.finished_at END
				FROM (
				    SELECT EXISTS (
				        SELECT 1
				        FROM session_urls_status AS earlier
				        JOIN session_urls_status AS current_work ON current_work.session_url_id = $2
				        LEFT JOIN session_url_import AS queued_import ON queued_import.session_url_id = current_work.session_url_id
				        WHERE earlier.session_id = $1 AND earlier.session_url_id < $2
				          AND (
				              (queued_import.session_url_id IS NULL AND (
				                  earlier.url_id = current_work.url_id
				                  OR earlier.url_id IN (SELECT url_id FROM urls WHERE url = ANY ($3::text[]))
				              ))
				              OR (
				                  md5(earlier.url) = ANY (ARRAY(SELECT md5(spelling) FROM unnest($3::text[]) AS spelling))
				                  AND earlier.url = ANY ($3::text[])
				              )
				          )
				    ) AS earlier, EXISTS (
				        SELECT 1 FROM pending_import_metadata WHERE session_url_id = $2
				    ) AS resume_metadata
				) AS seen
				WHERE work.session_id = $1 AND work.session_url_id = $2 AND work.status = 'pending'
				RETURNING work.status = 'skipped', seen.resume_metadata
			)SQL",
				std::move( bindings ) )
			.rows< bool, bool >()
	};
	if ( rows.empty() ) co_return DownloadWorkStart::unavailable;

	const auto [ skipped, resume ] { rows.row( 0 ) };
	if ( resume ) co_return DownloadWorkStart::resume_metadata;
	co_return skipped ? DownloadWorkStart::skipped : DownloadWorkStart::started;
}

runtime::Task< std::optional< PendingDownloadWork > > addFollowedDownloadUrl(
	DBContext& db,
	const DownloadSessionID session,
	const SessionUrlID parent,
	std::string url,
	Json::Value tags,
	Json::Value url_import,
	const bool discard_seen_url )
{
	const bool is_import { !url_import.isNull() };
	auto spellings { discard_seen_url && !is_import ? helpers::urlSpellings( url ) : std::vector< std::string > {} };
	std::optional< DBTransaction > transaction;
	if ( discard_seen_url || is_import )
	{
		transaction.emplace( co_await db.transaction() );

		// Serialize the lookup and insert for duplicate follows and queued imports.
		DBBindings session_bindings;
		session_bindings.bind( session );
		co_await transaction
			->query(
				"SELECT 1 FROM download_sessions WHERE session_id = $1 FOR NO KEY UPDATE",
				std::move( session_bindings ) )
			.result();
	}

	DBBindings bindings;
	bindings.bind( session );
	bindings.bind( parent );
	bindings.bind( url );
	bindings.bind(
		tags.isNull() ? std::nullopt : std::optional { Json::writeString( Json::StreamWriterBuilder {}, tags ) } );
	bindings.bind(
		!is_import ? std::nullopt :
			std::optional { Json::writeString( Json::StreamWriterBuilder {}, url_import ) } );
	bindings.bind( std::move( spellings ) );
	const auto canonical { helpers::canonicalizeUrl( url ) };
	bindings.bind( canonical ? std::optional { *canonical } : std::nullopt );
	std::string sql {
		R"SQL(
				WITH parent AS (
					SELECT session_id, session_url_id, root_id
					FROM session_urls_status
					WHERE session_id = $1 AND session_url_id = $2 AND status = 'active'
				), identity AS (
					SELECT COALESCE((SELECT url_id FROM urls WHERE url = $7),
					                (SELECT url_id FROM urls WHERE url = $3)) AS url_id
				), existing_import AS (
					SELECT work.session_url_id
					FROM parent
					JOIN session_urls_status AS work ON work.parent_id = parent.session_url_id
					JOIN session_url_import AS queued_import ON queued_import.session_url_id = work.session_url_id
					WHERE $5::jsonb IS NOT NULL AND md5(work.url) = md5($3) AND work.url = $3
					  AND queued_import.payload::text = $5::jsonb::text
				), retried AS (
					UPDATE session_urls_status AS work
					SET status = 'pending', finished_at = NULL, error_message = NULL, error_silenced = false
					FROM existing_import
					WHERE work.session_url_id = existing_import.session_url_id
					  AND work.status IN ('failed_error', 'canceled')
					RETURNING work.session_url_id
				), inserted AS (
					INSERT INTO session_urls_status (session_id, parent_id, url, tags, url_id)
					SELECT session_id, session_url_id, $3, $4::jsonb, identity.url_id
					FROM parent CROSS JOIN identity
					WHERE NOT EXISTS (SELECT 1 FROM existing_import)
					  AND ($5::jsonb IS NOT NULL OR NOT EXISTS (
					    SELECT 1
					    FROM session_urls_status AS seen
					    WHERE seen.session_id = $1 AND seen.url IS NOT NULL
					      -- Keep cycle prevention within a run, but let a subscription rediscover failed work.
					      AND (seen.status = 'unavailable' OR seen.root_id = parent.root_id OR NOT EXISTS (
					          SELECT 1 FROM session_urls_status AS failure
					          JOIN subscriptions AS sub ON sub.session_id = failure.session_id
					          WHERE failure.root_id = seen.root_id AND failure.status IN ('failed_error', 'canceled')
					      ))
					      AND (
					          (cardinality($6::text[]) > 0 AND seen.url_id = identity.url_id)
					          OR (
					              md5(seen.url) = ANY (ARRAY(SELECT md5(spelling) FROM unnest($6::text[]) AS spelling))
					              AND seen.url = ANY ($6::text[])
					          )
					      )
					))
					RETURNING session_url_id
				), import_payload AS (
					INSERT INTO session_url_import (session_url_id, payload)
					SELECT session_url_id, $5::jsonb FROM inserted WHERE $5::jsonb IS NOT NULL
				)
				SELECT COALESCE(inserted.session_url_id, retried.session_url_id)
				FROM parent LEFT JOIN inserted ON true LEFT JOIN retried ON true
			)SQL"
	};
	auto insert { transaction ? transaction->query( std::move( sql ), std::move( bindings ) ) :
	                            db.query( std::move( sql ), std::move( bindings ) ) };
	const auto rows { co_await insert.rows< std::optional< SessionUrlID > >() };
	if ( rows.empty() ) throw std::runtime_error { "The parent download URL is no longer active" };

	const auto [ id ] { rows.row( 0 ) };
	if ( transaction ) co_await transaction->commit();
	if ( !id ) co_return std::nullopt;

	co_return PendingDownloadWork {
		session, *id, std::move( url ), parent, std::move( tags ), std::nullopt, std::move( url_import )
	};
}

runtime::Task< std::optional< FollowedUrlImport > > followedUrlImport(
	DBContext& db,
	const SessionUrlID parent,
	std::string url,
	const Json::Value& url_import )
{
	DBBindings bindings;
	bindings.bind( parent );
	bindings.bind( std::move( url ) );
	bindings.bind( Json::writeString( Json::StreamWriterBuilder {}, url_import ) );
	const auto rows {
		co_await db
			.query(
				R"SQL(
				SELECT work.session_url_id, work.status::text, work.error_message
				FROM session_urls_status AS work
				JOIN session_url_import AS queued_import USING (session_url_id)
				WHERE work.parent_id = $1 AND md5(work.url) = md5($2) AND work.url = $2
				  AND queued_import.payload::text = $3::jsonb::text
			)SQL",
				std::move( bindings ) )
			.rows< SessionUrlID, std::string, std::optional< std::string > >()
	};
	if ( rows.empty() ) co_return std::nullopt;

	auto [ id, status, error ] { rows.row( 0 ) };
	co_return FollowedUrlImport { id, std::move( status ), std::move( error ) };
}

static runtime::Task< bool > sessionsHaveNoPendingWork( DBTransaction& transaction, DBBindings sessions )
{
	const auto rows {
		co_await transaction
			.query(
				"SELECT NOT EXISTS (SELECT 1 FROM session_urls_status WHERE session_id = ANY ($1::integer[]) "
				"AND status IN ('pending', 'active'))",
				std::move( sessions ) )
			.rows< bool >()
	};
	co_return std::get< 0 >( rows.row( 0 ) );
}

runtime::Task< bool > lockIdleDownloadSession( DBTransaction& transaction, const DownloadSessionID session )
{
	DBBindings bindings;
	bindings.bind( std::vector { session } );
	co_await transaction
		.query( "SELECT 1 FROM download_sessions WHERE session_id = ANY ($1::integer[]) FOR NO KEY UPDATE", bindings )
		.result();

	co_return co_await sessionsHaveNoPendingWork( transaction, std::move( bindings ) );
}

runtime::Task< bool > lockRemovableDownloadSessions(
	DBTransaction& transaction,
	std::vector< DownloadSessionID > sessions )
{
	if ( sessions.empty() ) co_return true;

	DBBindings bindings;
	bindings.bind( std::move( sessions ) );
	co_await transaction
		.query( "SELECT 1 FROM download_sessions WHERE session_id = ANY ($1::integer[]) FOR UPDATE", bindings )
		.result();

	co_return co_await sessionsHaveNoPendingWork( transaction, std::move( bindings ) );
}

runtime::Task< bool > renameDownloadSession( DBContext& db, const DownloadSessionID id, std::string name )
{
	DBBindings bindings;
	bindings.bind( id );
	bindings.bind( std::move( name ) );
	const auto rows {
		co_await db
			.query(
				"UPDATE download_sessions SET name = $2 WHERE session_id = $1 RETURNING session_id",
				std::move( bindings ) )
			.rows< DownloadSessionID >()
	};
	co_return !rows.empty();
}

runtime::Task< DownloadRemoval > deleteDownloadSession( DBContext& db, const DownloadSessionID id )
{
	auto transaction { co_await db.transaction() };

	DBBindings bindings;
	bindings.bind( id );

	// The scheduler locks a subscription before its session, so take the locks in the same order.
	co_await transaction.query( "SELECT 1 FROM subscriptions WHERE session_id = $1 FOR UPDATE", bindings ).result();

	if ( !co_await lockRemovableDownloadSessions( transaction, { id } ) ) co_return DownloadRemoval::busy;

	const auto deleted {
		co_await transaction
			.query( "DELETE FROM download_sessions WHERE session_id = $1 RETURNING session_id", std::move( bindings ) )
			.rows< DownloadSessionID >()
	};
	if ( deleted.empty() ) co_return DownloadRemoval::missing;

	co_await transaction.commit();
	co_return DownloadRemoval::removed;
}

static runtime::Task< std::vector< PendingDownloadWork > > resetDownloadWorkForRetry(
	DBTransaction& transaction,
	const DownloadSessionID session,
	const std::optional< SessionUrlID > item )
{
	DBBindings bindings;
	bindings.bind( session );
	bindings.bind( item );
	const auto rows {
		co_await transaction
			.query(
				R"SQL(
					WITH reset AS (
					    UPDATE session_urls_status AS work
					    SET status = 'pending', finished_at = NULL, error_message = NULL,
					        unavailable_reason = NULL, error_silenced = false
					    WHERE work.session_id = $1
					      AND ($2::integer IS NULL OR work.session_url_id = $2)
					      AND (work.status = 'failed_error' OR (
					          $2::integer IS NOT NULL
					          AND work.status IN ('completed', 'canceled', 'skipped_unparsable', 'unavailable')
					          AND NOT EXISTS (
					              SELECT 1 FROM session_url_import WHERE session_url_id = work.session_url_id
					          )
					      ))
					      AND (work.url IS NOT NULL OR EXISTS (
					          SELECT 1 FROM session_generator_invocation WHERE session_url_id = work.session_url_id
					      ))
					    RETURNING work.session_url_id, work.session_id, work.url, work.parent_id, work.tags
					)
					SELECT reset.session_url_id, reset.url, reset.parent_id, reset.tags::text,
					       queued_import.payload::text, generator.payload::text,
					       sub.subscription_id, COALESCE(sub.initial_sync_complete, false)
					FROM reset
					LEFT JOIN session_url_import AS queued_import USING (session_url_id)
					LEFT JOIN session_generator_invocation AS generator USING (session_url_id)
					LEFT JOIN subscriptions AS sub USING (session_id)
					ORDER BY reset.session_url_id
				)SQL",
				std::move( bindings ) )
			.rows<
				SessionUrlID,
				std::optional< std::string >,
				std::optional< SessionUrlID >,
				std::optional< std::string >,
				std::optional< std::string >,
				std::optional< std::string >,
				std::optional< SubscriptionID >,
				bool >()
	};
	const std::unique_ptr< Json::CharReader > reader { Json::CharReaderBuilder {}.newCharReader() };
	std::vector< PendingDownloadWork > pending;
	pending.reserve( rows.size() );
	for ( const auto& [ id, url, parent, stored_tags, stored_import, stored_generator, subscription, synced ] : rows )
	{
		Json::Value tags;
		if ( stored_tags ) tags = parseStoredJson( *reader, *stored_tags );

		Json::Value url_import;
		if ( stored_import ) url_import = parseStoredJson( *reader, *stored_import );

		std::optional< downloader::GeneratorInvocation > generator;
		if ( stored_generator ) generator = readGenerator( parseStoredJson( *reader, *stored_generator ) );

		pending.push_back(
			{
				session,
				id,
				url.value_or( "" ),
				parent,
				std::move( tags ),
				std::move( generator ),
				std::move( url_import ),
				subscription,
				synced,
			} );
	}

	co_return pending;
}

runtime::Task< std::expected< PendingDownloadWork, RetryDownloadWorkError > > retryDownloadWork(
	DBContext& db,
	const DownloadSessionID session,
	const SessionUrlID id )
{
	auto transaction { co_await db.transaction() };
	auto work { co_await resetDownloadWorkForRetry( transaction, session, id ) };
	if ( work.empty() )
	{
		DBBindings bindings;
		bindings.bind( session );
		bindings.bind( id );
		const auto rows {
			co_await transaction
				.query(
					"SELECT session_url_id FROM session_urls_status WHERE session_id = $1 AND session_url_id = $2",
					std::move( bindings ) )
				.rows< SessionUrlID >()
		};
		co_return std::unexpected {
			rows.empty() ? RetryDownloadWorkError::missing_item : RetryDownloadWorkError::not_retryable
		};
	}

	co_await transaction.commit();
	co_return std::move( work.front() );
}

runtime::Task< std::optional< std::vector< PendingDownloadWork > > > retryFailedDownloadWork(
	DBContext& db,
	const DownloadSessionID session )
{
	auto transaction { co_await db.transaction() };
	DBBindings bindings;
	bindings.bind( session );
	const auto rows {
		co_await transaction
			.query(
				"SELECT session_id FROM download_sessions WHERE session_id = $1 FOR NO KEY UPDATE",
				std::move( bindings ) )
			.rows< DownloadSessionID >()
	};
	if ( rows.empty() ) co_return std::nullopt;

	auto work { co_await resetDownloadWorkForRetry( transaction, session, std::nullopt ) };
	co_await transaction.commit();
	co_return work;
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

runtime::Task< SavedImport > addDownloadSessionRecord(
	DBContext& db,
	const SessionUrlID item,
	const ImportMetadata& data,
	const bool existing )
{
	auto transaction { co_await db.transaction() };
	DBBindings item_bindings;
	item_bindings.bind( item );
	co_await transaction
		.query(
			"SELECT session_id FROM download_sessions JOIN session_urls_status USING (session_id) "
			"WHERE session_url_id = $1 FOR NO KEY UPDATE OF download_sessions",
			item_bindings )
		.result();

	// Save the payload even if another item already linked this file.
	item_bindings.bind( data.record );
	item_bindings.bind( existing );
	item_bindings.bind( secret( Json::writeString( Json::StreamWriterBuilder {}, data.metadata ) ) );
	item_bindings.bind( secret( data.source_url ) );
	item_bindings.bind( data.posted_us );
	item_bindings.bind( data.source_us );
	const auto rows {
		co_await transaction
			.query(
				R"SQL(
				WITH current_work AS (
				    SELECT session_id FROM session_urls_status WHERE session_url_id = $1
				), linked AS (
				    INSERT INTO session_url_records (session_url_id, record_id, imported_time, existing)
				    SELECT $1, $2, file.cluster_store_time, $3
				    FROM current_work
				    LEFT JOIN file_info AS file ON file.record_id = $2
				    WHERE NOT EXISTS (
				        SELECT 1 FROM session_urls_status AS work
				        JOIN session_url_records AS result USING (session_url_id)
				        WHERE work.session_id = current_work.session_id AND result.record_id = $2
				    )
				    ON CONFLICT (session_url_id, record_id) DO NOTHING
				    RETURNING record_id
				)
				INSERT INTO pending_import_metadata
				    (session_url_id, record_id, metadata, source_url, posted_us, source_us)
				VALUES ($1, $2, $4::json, $5, $6, $7)
				RETURNING import_id, EXISTS (SELECT 1 FROM linked)
				)SQL",
				std::move( item_bindings ) )
			.rows< std::int64_t, bool >()
	};

	const auto [ id, linked ] { rows.row( 0 ) };
	co_await transaction.commit();
	co_return SavedImport { id, linked };
}

runtime::Task< std::vector< ImportMetadata > > pendingImportMetadata( DBContext& db, const SessionUrlID item )
{
	DBBindings bindings;
	bindings.bind( item );
	const auto rows {
		co_await db
			.query(
				R"SQL(
				SELECT import_id, record_id, metadata::text, source_url, posted_us, source_us
				FROM pending_import_metadata WHERE session_url_id = $1 ORDER BY import_id
				)SQL",
				std::move( bindings ) )
			.rows<
				std::int64_t,
				RecordID,
				std::string,
				std::string,
				std::optional< std::int64_t >,
				std::optional< std::int64_t > >()
	};

	const std::unique_ptr< Json::CharReader > reader { Json::CharReaderBuilder {}.newCharReader() };
	std::vector< ImportMetadata > pending;
	for ( const auto& [ id, record, metadata, url, posted, source ] : rows )
		pending.push_back( { id, record, parseStoredJson( *reader, metadata ), url, posted, source } );

	co_return pending;
}

runtime::Task<> completeImportMetadata( DBContext& db, const std::int64_t id )
{
	DBBindings bindings;
	bindings.bind( id );
	co_await db.query( "DELETE FROM pending_import_metadata WHERE import_id = $1", std::move( bindings ) ).result();
}

runtime::Task< std::optional< RecordID > > findDownloadSessionRecordByHash(
	DBContext& db,
	const SessionUrlID item,
	const SHA256& hash )
{
	DBBindings bindings;
	bindings.bind( item );
	bindings.bind( std::vector< std::byte > { hash.data().begin(), hash.data().end() } );
	const auto rows {
		co_await db
			.query(
				R"SQL(
				SELECT result.record_id
				FROM session_urls_status AS current_work
				JOIN session_urls_status AS work USING (session_id)
				JOIN session_url_records AS result ON result.session_url_id = work.session_url_id
				JOIN records AS record ON record.record_id = result.record_id
				WHERE current_work.session_url_id = $1 AND record.sha256 = $2
				LIMIT 1
				)SQL",
				std::move( bindings ) )
			.rows< RecordID >()
	};
	if ( rows.empty() ) co_return std::nullopt;

	co_return std::get< 0 >( rows.row( 0 ) );
}

runtime::Task< bool > downloadSessionHasLinkedUrl(
	DBContext& db,
	const SessionUrlID item,
	std::vector< std::string > spellings )
{
	DBBindings bindings;
	bindings.bind( item );
	bindings.bind( std::move( spellings ) );
	const auto rows {
		co_await db
			.query(
				R"SQL(
				SELECT EXISTS (
				    SELECT 1
				    FROM session_urls_status AS work
				    JOIN session_url_records AS result USING (session_url_id)
				    WHERE work.session_id = (SELECT session_id FROM session_urls_status WHERE session_url_id = $1)
				      AND (work.url_id IN (SELECT url_id FROM urls WHERE url = ANY ($2::text[]))
				           OR (md5(work.url) = ANY (ARRAY(SELECT md5(spelling) FROM unnest($2::text[]) AS spelling))
				               AND work.url = ANY ($2::text[]))
				           OR EXISTS (
				               SELECT 1 FROM urls
				               JOIN url_mappings USING (url_id)
				               WHERE urls.url_type = 'file' AND urls.url = ANY ($2::text[])
				                 AND url_mappings.record_id = result.record_id
				           ))
				)
				)SQL",
				std::move( bindings ) )
			.rows< bool >()
	};
	co_return std::get< 0 >( rows.row( 0 ) );
}

runtime::Task< bool > downloadSessionSeenUrl(
	DBContext& db,
	const SessionUrlID item,
	std::vector< std::string > spellings )
{
	DBBindings bindings;
	bindings.bind( item );
	bindings.bind( std::move( spellings ) );
	const auto rows {
		co_await db
			.query(
				//language=postgresql
				R"SQL(
				WITH item_session AS (
				    SELECT session_id FROM session_urls_status WHERE session_url_id = $1
				)
				SELECT EXISTS (
				    SELECT 1
				    FROM session_urls_status AS seen
				    WHERE seen.session_id = (SELECT session_id FROM item_session)
				      AND (seen.url_id IN (SELECT url_id FROM urls WHERE url = ANY ($2::text[]))
				           OR (md5(seen.url) = ANY (ARRAY(SELECT md5(spelling) FROM unnest($2::text[]) AS spelling))
				               AND seen.url = ANY ($2::text[])))
				) OR EXISTS (
				    SELECT 1
				    FROM urls
				    JOIN url_mappings USING (url_id)
				    JOIN session_url_records AS result USING (record_id)
				    JOIN session_urls_status AS work ON work.session_url_id = result.session_url_id
				    WHERE urls.url_type = 'file'
				      AND urls.url = ANY ($2::text[])
				      AND work.session_id = (SELECT session_id FROM item_session)
				)
				)SQL",
				std::move( bindings ) )
			.rows< bool >()
	};
	co_return std::get< 0 >( rows.row( 0 ) );
}

std::string_view downloadWorkStatus( const DownloadWorkOutcome outcome )
{
	switch ( outcome )
	{
		case DownloadWorkOutcome::completed:
			return "completed";
		case DownloadWorkOutcome::skipped:
			return "skipped";
		case DownloadWorkOutcome::skipped_unparsable:
			return "skipped_unparsable";
		case DownloadWorkOutcome::unavailable:
			return "unavailable";
	}

	std::unreachable();
}

runtime::Task< std::optional< FinishedDownloadWork > > finishDownloadWork(
	DBContext& db,
	const DownloadSessionID session,
	const SessionUrlID id,
	std::optional< std::string > error,
	std::optional< std::string > canonical_url,
	const DownloadWorkOutcome outcome,
	const bool dead_subscription,
	std::optional< std::string > unavailable_reason )
{
	if ( auto redacted { error ? downloader::redactUrls( *error ) : std::nullopt } ) error = std::move( redacted );

	DBBindings bindings;
	bindings.bind( session );
	bindings.bind( id );
	bindings.bind( error );
	bindings.bind( std::move( canonical_url ) );
	bindings.bind( std::string { downloadWorkStatus( outcome ) } );
	bindings.bind( dead_subscription );
	bindings.bind( std::move( unavailable_reason ) );
	const auto rows {
		co_await db
			.query(
				R"SQL(
				WITH outcome AS (
				    SELECT COALESCE($3::text, CASE WHEN EXISTS (
				        SELECT 1 FROM pending_import_metadata WHERE session_url_id = $2
				    ) THEN 'Import metadata is still pending' END) AS failure
				), url_identity AS MATERIALIZED (
				    SELECT (
				        SELECT url_id FROM urls
				        WHERE url = $4 OR url = (
				            SELECT url FROM session_urls_status WHERE session_id = $1 AND session_url_id = $2
				        )
				        ORDER BY (url = $4) DESC NULLS LAST
				        LIMIT 1 FOR KEY SHARE
				    ) AS url_id
				), finished AS (
				    UPDATE session_urls_status AS work
				    SET status = (CASE WHEN outcome.failure IS NOT NULL THEN 'failed_error'
				                       ELSE $5::text END)::session_url_status,
				        finished_at = now(), error_message = outcome.failure,
				        unavailable_reason = CASE WHEN outcome.failure IS NULL THEN $7::text END,
				        url_id = COALESCE(url_identity.url_id, work.url_id)
				    FROM url_identity CROSS JOIN outcome
				    WHERE session_id = $1 AND session_url_id = $2 AND status IN ('pending', 'active')
				    RETURNING work.error_message, work.parent_id, work.created_at
				), stop_subscription AS (
				    -- Ignore retries of old work and preserve a manual run requested during this check.
				    UPDATE subscriptions AS s SET dead = true
				    FROM finished
				    WHERE $6::boolean AND finished.parent_id IS NULL AND s.session_id = $1
				      AND NOT s.run_requested
				      AND (s.last_finished_at IS NULL OR s.last_finished_at < finished.created_at)
				      AND $2 = (
				          SELECT root.session_url_id FROM session_urls_status AS root
				          WHERE root.session_id = s.session_id AND root.parent_id IS NULL
				          ORDER BY root.session_url_id DESC LIMIT 1
				      )
				      AND EXISTS (SELECT 1 FROM session_generator_invocation WHERE session_url_id = $2)
				)
				SELECT error_message FROM finished
			)SQL",
				std::move( bindings ) )
			.rows< std::optional< std::string > >()
	};
	if ( rows.empty() ) co_return std::nullopt;

	co_return FinishedDownloadWork { std::get< 0 >( rows.row( 0 ) ) };
}

} // namespace idhan::db
