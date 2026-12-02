#include "downloadSessions.hpp"

#include <algorithm>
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

runtime::Task< NewDownloadSession > createDownloadSession(
	DBContext& db,
	std::optional< std::string > name,
	std::vector< std::string > urls )
{
	auto transaction { co_await db.transaction() };
	DBBindings session_bindings;
	session_bindings.bind( name );
	const auto sessions {
		co_await transaction
			.query(
				R"SQL(
				INSERT INTO download_sessions (session_id, name)
				SELECT id, COALESCE($1, 'Download session #' || id)
				FROM nextval(pg_get_serial_sequence('download_sessions', 'session_id')::regclass) AS ids(id)
				RETURNING session_id, name
			)SQL",
				std::move( session_bindings ) )
			.rows< DownloadSessionID, std::string >()
	};
	const auto [ id, saved_name ] { sessions.row( 0 ) };

	DBBindings url_bindings;
	url_bindings.bind( id );
	url_bindings.bind( urls );
	const auto rows {
		co_await transaction
			.query(
				R"SQL(
				INSERT INTO session_urls_status (session_id, url)
				SELECT $1, unnest($2::text[])
				RETURNING session_url_id, url
			)SQL",
				std::move( url_bindings ) )
			.rows< SessionUrlID, std::string >()
	};
	NewDownloadSession session { id, saved_name, {} };
	session.urls.reserve( rows.size() );
	for ( const auto& [ url_id, url ] : rows ) session.urls.push_back( { id, url_id, url, {}, {} } );

	std::ranges::sort( session.urls, {}, &PendingDownloadUrl::id );
	co_await transaction.commit();
	co_return session;
}

runtime::Task< std::vector< PendingDownloadUrl > > pendingDownloadUrls( DBContext& db )
{
	const auto rows {
		co_await db
			.query( R"SQL(
			SELECT session_id, session_url_id, url, parent_id, tags::text
			FROM session_urls_status
			WHERE status = 'pending'
			ORDER BY session_id, session_url_id
		)SQL" )
			.rows<
				DownloadSessionID,
				SessionUrlID,
				std::string,
				std::optional< SessionUrlID >,
				std::optional< std::string > >()
	};
	const std::unique_ptr< Json::CharReader > reader { Json::CharReaderBuilder {}.newCharReader() };
	std::vector< PendingDownloadUrl > urls;
	urls.reserve( rows.size() );
	for ( const auto& [ session, id, url, parent, stored_tags ] : rows )
	{
		Json::Value tags;
		if ( stored_tags )
		{
			const auto* begin { stored_tags->data() };
			const bool parsed { reader->parse( begin, begin + stored_tags->size(), &tags, nullptr ) };
			if ( !parsed ) throw std::runtime_error { "Invalid stored download URL tags" };
		}

		urls.push_back( { session, id, url, parent, std::move( tags ) } );
	}

	co_return urls;
}

runtime::Task< PendingDownloadUrl > addFollowedDownloadUrl(
	DBContext& db,
	const DownloadSessionID session,
	const SessionUrlID parent,
	std::string url,
	Json::Value tags )
{
	DBBindings bindings;
	bindings.bind( session );
	bindings.bind( parent );
	bindings.bind( url );
	std::optional< std::string > stored_tags;
	if ( !tags.isNull() ) stored_tags = Json::writeString( Json::StreamWriterBuilder {}, tags );

	bindings.bind( stored_tags );
	const auto rows {
		co_await db
			.query(
				R"SQL(
				INSERT INTO session_urls_status (session_id, parent_id, url, tags)
				SELECT session_id, session_url_id, $3, $4::jsonb
				FROM session_urls_status
				WHERE session_id = $1 AND session_url_id = $2 AND status = 'pending'
				RETURNING session_url_id
			)SQL",
				std::move( bindings ) )
			.rows< SessionUrlID >()
	};
	if ( rows.empty() ) throw std::runtime_error { "The parent download URL is no longer pending" };

	const auto [ id ] { rows.row( 0 ) };
	co_return PendingDownloadUrl { session, id, std::move( url ), parent, std::move( tags ) };
}

runtime::Task<> finishDownloadUrl(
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
				WHERE session_id = $1 AND session_url_id = $2 AND status = 'pending'
			)SQL",
			std::move( bindings ) )
		.result();
}

}
