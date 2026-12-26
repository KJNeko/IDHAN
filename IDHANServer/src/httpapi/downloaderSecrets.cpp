#include "downloaderSecrets.hpp"

#include <json/json.h>

#include <ada.h>
#include <memory>
#include <optional>
#include <string_view>
#include <utility>

#include "db/downloaderSecrets.hpp"
#include "idhan/downloader/URLHostname.hpp"
#include "jsonBody.hpp"

namespace idhan::httpapi
{

std::optional< std::string > downloaderHostname( const std::string& input )
{
	if ( input.empty() || input.contains( '\0' ) ) return std::nullopt;

	if ( input.find_first_of( "/\\?#@ \t\r\n" ) != std::string::npos ) return std::nullopt;

	if ( input.contains( ':' ) && !( input.starts_with( '[' ) && input.ends_with( ']' ) ) ) return std::nullopt;

	const auto parsed_e { ada::parse< ada::url_aggregator >( "https://" + input + "/" ) };
	if ( !parsed_e.has_value() ) return std::nullopt;

	const auto& parsed { parsed_e.value() };
	const auto hostname { downloader::normalizeHostname( parsed.get_hostname() ) };
	if ( hostname.empty() || hostname.starts_with( '.' ) || hostname.ends_with( '.' ) || hostname.contains( ".." ) )
		return std::nullopt;

	return std::string { hostname };
}

static bool validSecretObject( const Json::Value& object )
{
	if ( !object.isObject() ) return false;

	for ( auto field = object.begin(); field != object.end(); ++field )
	{
		if ( field.name().contains( '\0' ) ) return false;

		if ( field->isObject() || field->isArray() ) return false;

		if ( field->isString() && field->asString().contains( '\0' ) ) return false;
	}

	return true;
}

http::HTTPTask< http::JsonResult< DownloaderSecretHosts > > listDownloaderSecrets( db::DBContext& db )
{
	auto hostnames { co_await db::listDownloaderSecretHosts( db ) };
	http::JsonResponse< DownloaderSecretHosts > response { DownloaderSecretHosts { std::move( hostnames ) } };
	response.headers.set( "Cache-Control", "no-store" );
	co_return response;
}

http::HTTPTask< http::JsonResult< DownloaderSecretsUpdated > > setDownloaderSecrets(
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
		if ( !hostname ) co_return http::Response::error( 400, "Expected a bare hostname for downloader secrets" );

		if ( updates.isMember( *hostname ) ) co_return http::Response::error( 400, "Duplicate normalized hostname" );

		if ( !entry->isNull() && !validSecretObject( *entry ) )
			co_return http::Response::error( 400, "Expected an object of scalar secrets or null for each hostname" );

		updates[ *hostname ] = std::move( *entry );
	}

	co_await db::updateDownloaderSecrets( db, std::move( updates ) );
	http::JsonResponse< DownloaderSecretsUpdated > response { DownloaderSecretsUpdated { true } };
	response.headers.set( "Cache-Control", "no-store" );
	co_return response;
}

} // namespace idhan::httpapi
