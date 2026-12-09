#include "downloaderUserAgents.hpp"

#include <utility>

#include "idhan/db/DBContext.hpp"

namespace idhan::db
{

runtime::Task< DownloaderUserAgents > downloaderUserAgents( DBContext& db )
{
	const auto rows { co_await db.query( "SELECT hostname, user_agent FROM downloader_user_agents" )
	                      .rows< std::string, std::string >() };

	DownloaderUserAgents user_agents;
	for ( const auto& [ hostname, user_agent ] : rows ) user_agents.emplace( hostname, user_agent );

	co_return user_agents;
}

runtime::Task<> updateDownloaderUserAgents( DBContext& db, Json::Value updates )
{
	DBBindings bindings;
	bindings.bind( Json::writeString( Json::StreamWriterBuilder {}, updates ) );
	co_await db
		.query(
			R"SQL(
		WITH updates AS (
			SELECT key AS hostname, value AS user_agent
			FROM jsonb_each($1::jsonb)
		), removed AS (
			DELETE FROM downloader_user_agents USING updates
			WHERE downloader_user_agents.hostname = updates.hostname AND updates.user_agent = 'null'::jsonb
		)
		INSERT INTO downloader_user_agents (hostname, user_agent)
		SELECT hostname, user_agent #>> '{}' FROM updates WHERE user_agent <> 'null'::jsonb
		ORDER BY hostname
		ON CONFLICT (hostname) DO UPDATE SET user_agent = EXCLUDED.user_agent
	)SQL",
			std::move( bindings ) )
		.result();
}

} // namespace idhan::db
