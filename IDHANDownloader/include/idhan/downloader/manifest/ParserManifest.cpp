#include "ParserManifest.hpp"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <stdexcept>

#include "JsonDecoding.hpp"

using namespace idhan::downloader::manifest_json;

ParserManifest::ParserManifest( const element json ) :
  m_format_version { read< std::uint32_t >( json, "formatVersion" ) },
  m_sdk_version { read< std::string >( json, "sdkVersion" ) },
  m_id { read< std::string >( json, "id" ) },
  m_version { read< std::uint64_t >( json, "version" ) },
  m_options { list< ParserOption >( json, "options", true ) },
  m_handlers { list< ParserHandler >( json, "handlers", true ) },
  m_discoveries { list< ParserDiscovery >( json, "discoveries", true ) },
  m_cookies { list< ParserCookie >( json, "cookies" ) },
  m_sensitive_query { list< std::string >( json, "sensitiveQuery" ) }
{
	if ( m_format_version != 1 ) invalid( "formatVersion", "unsupported manifest version" );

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
