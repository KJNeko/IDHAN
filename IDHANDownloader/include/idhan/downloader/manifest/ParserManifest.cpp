#include "ParserManifest.hpp"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <stdexcept>

#include "JsonDecoding.hpp"

using namespace idhan::downloader::manifest_json;

static ParserOAuth::Fields fields( const element json, const std::string_view name )
{
	ParserOAuth::Fields result;
	if ( const auto values { field( json, name ) } )
		for ( const auto entry : object( *values ) )
			result.emplace_back( entry.key, decode< std::string >( entry.value ) );
	return result;
}

static std::optional< ParserOAuth > oauth( const element json )
{
	const auto config { field( json, "oauth" ) };
	if ( !config ) return std::nullopt;

	ParserOAuth result {
		.token_url = read< std::string >( *config, "tokenUrl" ),
		.credentials_host = read< std::string >( *config, "credentialsHost" ),
		.default_client_id = optional< std::string >( *config, "defaultClientId" ).value_or( "" ),
		.default_client_secret = optional< std::string >( *config, "defaultClientSecret" ).value_or( "" ),
		.setup_instructions = optional< std::string >( *config, "setupInstructions" ),
		.headers = fields( *config, "headers" ),
		.token_parameters = fields( *config, "tokenParameters" ),
		.response_key = optional< std::string >( *config, "responseKey" ),
	};
	if ( const auto signature { field( *config, "md5Timestamp" ) } )
		result.md5_timestamp = ParserOAuth::TimestampSignature {
			read< std::string >( *signature, "timeHeader" ),
			read< std::string >( *signature, "hashHeader" ),
			read< std::string >( *signature, "salt" ),
		};
	if ( const auto authorization { field( *config, "authorization" ) } )
		result.authorization = ParserOAuth::Authorization {
			.url = read< std::string >( *authorization, "url" ),
			.redirect_uri = read< std::string >( *authorization, "redirectUri" ),
			.parameters = fields( *authorization, "parameters" ),
			.exchange_parameters = fields( *authorization, "exchangeParameters" ),
			.exchange_headers = fields( *authorization, "exchangeHeaders" ),
			.send_state = optional< bool >( *authorization, "sendState" ).value_or( true ),
			.send_redirect_uri = optional< bool >( *authorization, "sendRedirectUri" ).value_or( true ),
			.send_client_id = optional< bool >( *authorization, "sendClientId" ).value_or( true ),
		};
	return result;
}

ParserManifest::ParserManifest( const element json ) :
  m_format_version { read< std::uint32_t >( json, "formatVersion" ) },
  m_sdk_version { read< std::string >( json, "sdkVersion" ) },
  m_id { read< std::string >( json, "id" ) },
  m_version { read< std::uint64_t >( json, "version" ) },
  m_options { list< ParserOption >( json, "options", true ) },
  m_handlers { list< ParserHandler >( json, "handlers", true ) },
  m_discoveries { list< ParserDiscovery >( json, "discoveries", true ) },
  m_cookies { list< ParserCookie >( json, "cookies" ) },
  m_sensitive_query { list< std::string >( json, "sensitiveQuery" ) },
  m_oauth { oauth( json ) }
{
	if ( m_format_version != 1 ) invalid( "formatVersion", "unsupported manifest version" );
	if ( m_oauth )
	{
		const auto option { std::ranges::find( m_options, std::string_view { "oauth" }, &ParserOption::m_name ) };
		if ( option != m_options.end() && option->m_type == ParserOption::Type::BOOLEAN )
			m_oauth->enabled_by_default = std::get< bool >( option->m_default );
	}

	spdlog::info(
		"Parser manifest {} v{} (format {}, SDK {}): {} options, {} handlers, {} discovery hooks, {} cookies",
		m_id,
		m_version,
		m_format_version,
		m_sdk_version,
		m_options.size(),
		m_handlers.size(),
		m_discoveries.size(),
		m_cookies.size() );
}

const ParserHandler* ParserManifest::findHandler( const std::string_view id ) const
{
	const auto handler { std::ranges::find( m_handlers, id, &ParserHandler::m_id ) };
	if ( handler == m_handlers.end() ) return nullptr;

	return &*handler;
}

const ParserHandler& ParserManifest::generatorHandler( const std::string_view id ) const
{
	const auto* handler { findHandler( id ) };
	if ( !handler ) throw std::invalid_argument { "Unknown generator: " + std::string { id } };

	if ( handler->m_url_only )
		throw std::invalid_argument { "Generator requires URL submission: " + std::string { id } };

	return *handler;
}
