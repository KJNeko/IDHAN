#include "ParserSite.hpp"

#include <folly/base64.h>

#include <utility>

#include "ParserHost.hpp"
#include "SessionRequests.hpp"
#include "idhan/downloader/bindings/promise/completePromise.hpp"

namespace idhan::downloader
{

ParserSite::ParserSite( std::shared_ptr< ParserHost > host, std::string parser, ada::url_aggregator origin ) :
  m_host( std::move( host ) ),
  m_parser( std::move( parser ) ),
  m_origin( std::move( origin ) )
{}

js::JSValueHandle ParserSite::setCookie( const js::JSObject& receiver, std::string name, std::string value )
{
	storeCookie( std::move( name ), std::move( value ) );
	return js::resolveUndefined( receiver.context() );
}

js::JSValueHandle ParserSite::setBasicAuth( const js::JSObject& receiver, std::string username, std::string password )
{
	m_authorization = "Basic " + folly::base64Encode( username + ":" + password );
	return js::resolveUndefined( receiver.context() );
}

void ParserSite::storeCookie( std::string name, std::string value )
{
	m_cookies.insert_or_assign( std::move( name ), std::move( value ) );
}

void ParserSite::setBrowserCookies( std::vector< BrowserCookie > cookies )
{
	if ( !cookies.empty() )
		m_browser_cookies =
			std::make_shared< BrowserCookies >( std::string { m_origin.get_origin() }, std::move( cookies ), m_host );
}

void ParserSite::authorize( network::NetworkContext::Request& request ) const
{
	const auto target_e { ada::parse< ada::url_aggregator >( request.url ) };
	if ( !target_e.has_value() ) return;

	if ( target_e->get_origin() != m_origin.get_origin() ) return;

	request.browser_cookies = m_browser_cookies;

	const bool authorizes { m_authorization && !request.hasHeader( "Authorization" ) };
	if ( authorizes ) addHeader( request, "Authorization", *m_authorization );

	std::string cookies {};
	for ( const auto& [ name, value ] : m_cookies )
	{
		if ( !cookies.empty() ) cookies += "; ";

		cookies += name + "=" + value;
	}

	if ( !cookies.empty() ) addHeader( request, "Cookie", std::move( cookies ) );
}

} // namespace idhan::downloader
