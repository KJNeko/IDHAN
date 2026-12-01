#include "downloadSessions.hpp"

#include <memory>
#include <stdexcept>
#include <utility>

#include "idhan/db/DBContext.hpp"
#include "idhan/downloader/session/ParserHost.hpp"
#include "idhan/downloader/session/SessionPersistence.hpp"

namespace idhan::db
{

static Json::Value decodeJson( const std::string& text )
{
	const std::unique_ptr< Json::CharReader > reader { Json::CharReaderBuilder {}.newCharReader() };
	Json::Value document;
	if ( !reader->parse( text.data(), text.data() + text.size(), &document, nullptr ) )
		throw std::runtime_error { "Invalid saved downloader JSON" };

	return document;
}

runtime::Task< downloader::DownloadSessionInfo > createDownloadSession(
	DBTransaction& transaction, std::optional< std::string > name, const bool subscription )
{
	DBBindings bindings;
	bindings.bind( name );
	bindings.bind( subscription );
	const auto rows { co_await transaction.query( R"SQL(
		INSERT INTO download_sessions (download_session_id, name, is_subscription)
		SELECT id, COALESCE($1, 'Download session #' || id), $2
		FROM nextval(pg_get_serial_sequence('download_sessions', 'download_session_id')::regclass) AS ids(id)
		RETURNING download_session_id, name
	)SQL", std::move( bindings ) ).rows< DownloadSessionID, std::string >() };
	const auto [ id, saved_name ] { rows.row( 0 ) };
	co_return downloader::DownloadSessionInfo { id, saved_name, subscription };
}

runtime::Task< std::optional< bool > > lockDownloadSession( DBTransaction& transaction, const DownloadSessionID id )
{
	DBBindings bindings;
	bindings.bind( id );
	const auto rows { co_await transaction.query( R"SQL(
		SELECT is_subscription FROM download_sessions WHERE download_session_id = $1 FOR UPDATE
	)SQL", std::move( bindings ) ).rows< bool >() };
	if ( rows.empty() ) co_return std::nullopt;

	co_return std::get< 0 >( rows.row( 0 ) );
}

runtime::Task< DownloadSessionUrlID > addDownloadUrl(
	DBTransaction& transaction, const DownloadSessionID id, const downloader::SessionEntry& entry )
{
	DBBindings bindings;
	bindings.bind( id );
	bindings.bind( entry.parent_id );
	bindings.bind( entry.comparison_key );
	bindings.bind( entry.normalized_url );
	bindings.bind( entry.url );
	bindings.bind( Json::writeString( Json::StreamWriterBuilder {}, entry.tags ) );
	bindings.bind( entry.parser );
	bindings.bind( entry.url_class );
	bindings.bind( entry.origin );
	bindings.bind( entry.parser_discovered );
	const auto rows { co_await transaction.query( R"SQL(
		WITH duplicate AS (
		    SELECT EXISTS (
		        SELECT 1
		        FROM download_session_urls
		        WHERE download_session_id = $1
		            AND state <> 'skipped_already_seen'
		            AND md5(COALESCE(comparison_key, url)) IN (md5($3), md5($4))
		            AND (comparison_key = $3 OR (comparison_key IS NULL AND url = $4))
		    ) AS found
		),
		next_url_id AS (
		    SELECT COALESCE(MAX(download_session_url_id), 0) + 1 AS id
		    FROM download_session_urls
		    WHERE download_session_id = $1
		),
		inserted AS (
		    INSERT INTO download_session_urls (
		        download_session_id, download_session_url_id, parent_url_id,
		        comparison_key, url, request_url, inherited_tags, parser_id, url_class,
		        site_origin, parser_discovered, state, finished_at
		    )
		    SELECT $1, (SELECT id FROM next_url_id), NULLIF($2, 0),
		        $3, $4, $5, $6::jsonb, NULLIF($7, ''), NULLIF($8, ''),
		        NULLIF($9, ''), $10,
		        CASE WHEN found THEN 'skipped_already_seen' ELSE 'pending' END,
		        CASE WHEN found THEN now() END
		    FROM duplicate
		    WHERE NOT found OR $2 <> 0
		    RETURNING download_session_url_id, state
		),
		touch_session AS (
		    UPDATE download_sessions
		    SET last_used_at = now()
		    WHERE download_session_id = $1 AND EXISTS (SELECT 1 FROM inserted)
		)
		SELECT download_session_url_id
		FROM inserted
		WHERE state = 'pending'
	)SQL", std::move( bindings ) ).rows< DownloadSessionUrlID >() };
	if ( rows.empty() ) co_return 0;

	co_return std::get< 0 >( rows.row( 0 ) );
}

runtime::Task<> removeDownloadSession( DBTransaction& transaction, const DownloadSessionID id )
{
	DBBindings bindings;
	bindings.bind( id );
	co_await transaction.query( "DELETE FROM download_sessions WHERE download_session_id = $1", std::move( bindings ) )
		.result();
}

runtime::Task< std::vector< downloader::DownloadSessionInfo > > listDownloadSessions( DBContext& db )
{
	const auto rows { co_await db.query( R"SQL(
		SELECT download_session_id, name, is_subscription FROM download_sessions ORDER BY download_session_id
	)SQL" ).rows< DownloadSessionID, std::string, bool >() };
	std::vector< downloader::DownloadSessionInfo > sessions;
	sessions.reserve( rows.size() );
	for ( const auto& [ id, name, subscription ] : rows ) sessions.push_back( { id, name, subscription } );

	co_return sessions;
}

runtime::Task< std::optional< downloader::DownloadSessionStatus > > downloadSessionStatus(
	DBContext& db, const DownloadSessionID id )
{
	DBBindings bindings;
	bindings.bind( id );
	const auto rows { co_await db.query( R"SQL(
		SELECT
		    sessions.name,
		    sessions.is_subscription,
		    COALESCE((
		        SELECT jsonb_agg(
		            jsonb_strip_nulls(jsonb_build_object(
		                'id', urls.download_session_url_id,
		                'parent_id', urls.parent_url_id,
		                'url', COALESCE(urls.request_url, urls.url),
		                'status', CASE urls.state
		                    WHEN 'pending' THEN
		                        CASE WHEN urls.deferred_reason IS NULL THEN 'queued' ELSE 'deferred' END
		                    WHEN 'processing' THEN 'running'
		                    WHEN 'imported' THEN 'completed'
		                    WHEN 'imported_previously' THEN 'completed'
		                    WHEN 'skipped_already_imported' THEN 'completed'
		                    WHEN 'skipped_already_seen' THEN 'already_explored'
		                    WHEN 'skipped_no_url_class' THEN 'unsupported'
		                    ELSE urls.state
		                END,
		                'error', COALESCE(urls.deferred_reason, failures.message),
		                'imports', COALESCE((
		                    SELECT jsonb_agg(
		                        jsonb_build_object('recordId', records.record_id, 'existing', NOT records.was_imported)
		                        ORDER BY records.record_id
		                    )
		                    FROM download_session_url_records AS records
		                    WHERE records.download_session_id = urls.download_session_id
		                        AND records.download_session_url_id = urls.download_session_url_id
		                ), '[]'::jsonb)
		            ))
		            ORDER BY urls.download_session_url_id
		        )
		        FROM download_session_urls AS urls
		        LEFT JOIN download_session_url_failures AS failures
		            USING (download_session_id, download_session_url_id)
		        WHERE urls.download_session_id = sessions.download_session_id
		    ), '[]'::jsonb)::text
		FROM download_sessions AS sessions
		WHERE sessions.download_session_id = $1
	)SQL", std::move( bindings ) ).rows< std::string, bool, std::string >() };
	if ( rows.empty() ) co_return std::nullopt;

	const auto [ name, subscription, urls ] { rows.row( 0 ) };
	downloader::SessionProgress progress { 0, 0, false, Json::Value { Json::arrayValue }, decodeJson( urls ) };
	for ( const auto& node : std::as_const( progress.urls ) )
	{
		const auto status { node[ "status" ].asString() };
		progress.pending += status == "queued" || status == "deferred";
		progress.running += status == "running";
		progress.failed |= status == "failed";
		if ( status == "completed" || status == "unsupported" || status == "failed" )
		{
			auto result { node };
			result.removeMember( "id" );
			result.removeMember( "parent_id" );
			progress.results.append( std::move( result ) );
		}
	}

	co_return downloader::DownloadSessionStatus { { id, name, subscription }, std::move( progress ) };
}

runtime::Task< std::vector< PendingDownloadUrl > > restoreDownloadQueue( DBContext& db )
{
	auto transaction { co_await db.transaction() };
	co_await transaction.query( R"SQL(
		UPDATE download_session_urls SET state = 'pending', deferred_reason = NULL
		WHERE state = 'processing' OR (state = 'pending' AND deferred_reason IS NOT NULL)
	)SQL" ).result();

	const auto rows { co_await transaction.query( R"SQL(
		SELECT download_session_id, download_session_url_id, COALESCE(parent_url_id, 0),
		       COALESCE(request_url, url), url, COALESCE(comparison_key, ''),
		       COALESCE(inherited_tags, 'null'::jsonb)::text, COALESCE(parser_id, ''),
		       COALESCE(url_class, ''), COALESCE(site_origin, ''), parser_discovered
		FROM download_session_urls WHERE state = 'pending'
		ORDER BY download_session_id, download_session_url_id
	)SQL" ).rows< DownloadSessionID, DownloadSessionUrlID, DownloadSessionUrlID, std::string, std::string,
	               std::string, std::string, std::string, std::string, std::string, bool >() };
	std::vector< PendingDownloadUrl > pending;
	pending.reserve( rows.size() );
	for ( const auto& [ session, id, parent, request, url, key, tags, parser, url_class, origin, discovered ] : rows )
	{
		pending.push_back( { session, { .url = request, .tags = decodeJson( tags ), .normalized_url = url,
			.parser = parser, .url_class = url_class, .origin = origin, .id = id, .parent_id = parent,
			.comparison_key = key, .parser_discovered = discovered } } );
	}

	co_await transaction.commit();
	co_return pending;
}

runtime::Task< Json::Value > readDownloadHosts( DBContext& db )
{
	const auto rows { co_await db.query( "SELECT hosts::text FROM download_network_state WHERE singleton" )
		.rows< std::string >() };
	if ( rows.empty() ) co_return Json::Value {};

	co_return decodeJson( std::get< 0 >( rows.row( 0 ) ) );
}

runtime::Task<> saveDownloadHosts( DBContext& db, Json::Value hosts )
{
	DBBindings bindings;
	bindings.bind( Json::writeString( Json::StreamWriterBuilder {}, hosts ) );
	co_await db.query( R"SQL(
		INSERT INTO download_network_state (singleton, hosts) VALUES (true, $1::jsonb)
		ON CONFLICT (singleton) DO UPDATE SET hosts = EXCLUDED.hosts
	)SQL", std::move( bindings ) ).result();
}

class DownloadSessionPersistence final : public downloader::SessionPersistence
{
	DBContext& m_db;
	DownloadSessionID m_session;

	DBBindings key( const DownloadSessionUrlID id ) const
	{
		DBBindings bindings;
		bindings.bind( m_session );
		bindings.bind( id );
		return bindings;
	}

  public:

	DownloadSessionPersistence( DBContext& db, const DownloadSessionID session ) : m_db( db ), m_session( session ) {}

	runtime::Task< DownloadSessionUrlID > enqueue( const downloader::SessionEntry& entry ) override
	{
		auto transaction { co_await m_db.transaction() };
		const auto locked { co_await lockDownloadSession( transaction, m_session ) };
		if ( !locked.has_value() ) throw std::runtime_error { "Download session was deleted" };

		const auto id { co_await addDownloadUrl( transaction, m_session, entry ) };
		co_await transaction.commit();
		co_return id;
	}

	runtime::Task< bool > claim( const DownloadSessionUrlID id ) override
	{
		const auto rows { co_await m_db.query( R"SQL(
			UPDATE download_session_urls SET state = 'processing', deferred_reason = NULL
			WHERE download_session_id = $1 AND download_session_url_id = $2 AND state = 'pending'
			RETURNING download_session_url_id
		)SQL", key( id ) ).rows< DownloadSessionUrlID >() };
		co_return !rows.empty();
	}

	runtime::Task<> finish( DownloadSessionUrlID id, std::string status, std::string error ) override
	{
		auto bindings { key( id ) };
		bindings.bind( status );
		bindings.bind( error );
		co_await m_db.query( R"SQL(
			WITH finished AS (
				UPDATE download_session_urls
				SET state = CASE $3 WHEN 'deferred' THEN 'pending' WHEN 'unsupported' THEN 'skipped_no_url_class' ELSE $3 END,
				    finished_at = CASE WHEN $3 <> 'deferred' THEN now() END,
				    deferred_reason = CASE WHEN $3 = 'deferred' THEN $4 END
				WHERE download_session_id = $1 AND download_session_url_id = $2 AND state = 'processing'
				RETURNING download_session_id, download_session_url_id
			)
			INSERT INTO download_session_url_failures (download_session_id, download_session_url_id, message)
			SELECT download_session_id, download_session_url_id, COALESCE(NULLIF($4, ''), 'Downloader parser failed')
			FROM finished WHERE $3 = 'failed'
			ON CONFLICT (download_session_id, download_session_url_id) DO UPDATE SET message = EXCLUDED.message
		)SQL", std::move( bindings ) ).result();
	}

	runtime::Task<> selectParser(
		DownloadSessionUrlID id, std::string parser, std::string url_class, std::string origin ) override
	{
		auto bindings { key( id ) };
		bindings.bind( parser );
		bindings.bind( url_class );
		bindings.bind( origin );
		co_await m_db.query( R"SQL(
			UPDATE download_session_urls SET parser_id = $3, url_class = $4, site_origin = $5, parser_discovered = true
			WHERE download_session_id = $1 AND download_session_url_id = $2 AND state = 'processing'
		)SQL", std::move( bindings ) ).result();
	}

	runtime::Task<> recordImport( const DownloadSessionUrlID id, const downloader::ImportOutcome& outcome ) override
	{
		if ( !outcome.record_id ) co_return;

		auto transaction { co_await m_db.transaction() };
		const auto locked { co_await lockDownloadSession( transaction, m_session ) };
		if ( !locked.has_value() ) co_return;

		auto bindings { key( id ) };
		bindings.bind( *outcome.record_id );
		bindings.bind( !outcome.existing );
		co_await transaction.query( R"SQL(
			WITH associated AS (
			    INSERT INTO download_session_url_records AS url_record (
			        download_session_id, download_session_url_id, record_id, was_imported
			    )
			    SELECT download_session_id, download_session_url_id, $3, $4
			    FROM download_session_urls
			    WHERE download_session_id = $1 AND download_session_url_id = $2
			    ON CONFLICT (download_session_id, download_session_url_id, record_id) DO UPDATE
			        SET was_imported = url_record.was_imported OR EXCLUDED.was_imported
			    RETURNING download_session_id, record_id, was_imported
			),
			updated_session_record AS (
			    INSERT INTO download_session_records AS session_record (download_session_id, record_id, was_imported)
			    SELECT download_session_id, record_id, was_imported FROM associated
			    ON CONFLICT (download_session_id, record_id) DO UPDATE
			        SET was_imported = true
			        WHERE EXCLUDED.was_imported AND NOT session_record.was_imported
			    RETURNING was_imported
			)
			UPDATE download_sessions
			SET total_imported_count = total_imported_count + 1
			WHERE download_session_id = $1
			    AND EXISTS (SELECT 1 FROM updated_session_record WHERE was_imported)
		)SQL", std::move( bindings ) ).result();
		co_await transaction.commit();
	}
};

std::shared_ptr< downloader::SessionPersistence > downloadSessionPersistence( DBContext& db, const DownloadSessionID id )
{
	return std::make_shared< DownloadSessionPersistence >( db, id );
}

}
