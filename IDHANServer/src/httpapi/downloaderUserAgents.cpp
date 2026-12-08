#include "downloaderUserAgents.hpp"

#include <json/json.h>

#include <atomic>
#include <memory>
#include <utility>

#include "db/downloaderUserAgents.hpp"
#include "downloader/ServerDownloadSessions.hpp"
#include "downloaderSecrets.hpp"
#include "idhan/downloader/bindings/fetch/HttpSyntax.hpp"
#include "jsonBody.hpp"

namespace idhan::httpapi
{

static std::atomic< downloader::ServerDownloadSessions* > user_agent_service {};

void setDownloaderUserAgentService( downloader::ServerDownloadSessions* service ) noexcept
{
	user_agent_service = service;
}

http::HTTPTask< http::JsonResult< DownloaderUserAgentOverrides > > listDownloaderUserAgents( db::DBContext& db )
{
	auto stored { co_await db::downloaderUserAgents( db ) };
	DownloaderUserAgentOverrides overrides {};
	for ( auto& [ hostname, user_agent ] : stored ) overrides.hosts.emplace( hostname, std::move( user_agent ) );

	co_return http::JsonResponse< DownloaderUserAgentOverrides > { std::move( overrides ) };
}

http::HTTPTask< http::JsonResult< DownloaderUserAgentsUpdated > > setDownloaderUserAgents(
	db::DBContext& db,
	http::RequestContext context )
{
	auto text_e { readValidatedJsonBody( context ) };
	if ( !text_e.has_value() ) co_return std::move( text_e.error() );

	const auto& text { *text_e };
	Json::CharReaderBuilder builder;
	builder[ "rejectDupKeys" ] = true;
	const std::unique_ptr< Json::CharReader > reader { builder.newCharReader() };
	Json::Value document;
	if ( !reader->parse( text.data(), text.data() + text.size(), &document, nullptr ) || !document.isObject() )
		co_return http::Response::error( 400, "Expected a JSON object with unique hostname keys" );

	Json::Value updates { Json::objectValue };
	for ( auto entry = document.begin(); entry != document.end(); ++entry )
	{
		const auto hostname { downloaderHostname( entry.name() ) };
		if ( !hostname ) co_return http::Response::error( 400, "Expected a bare hostname for each User-Agent" );

		if ( updates.isMember( *hostname ) ) co_return http::Response::error( 400, "Duplicate normalized hostname" );

		const bool valid_user_agent { entry->isString() && network::isUserAgent( entry->asString() ) };
		if ( !entry->isNull() && !valid_user_agent )
			co_return http::Response::error(
				400, "Expected a non-empty User-Agent without control characters, or null, for each hostname" );

		updates[ *hostname ] = std::move( *entry );
	}

	co_await db::updateDownloaderUserAgents( db, std::move( updates ) );
	if ( auto* service = user_agent_service.load() ) co_await service->reloadUserAgents();

	co_return http::JsonResponse< DownloaderUserAgentsUpdated > { DownloaderUserAgentsUpdated { true } };
}

} // namespace idhan::httpapi
