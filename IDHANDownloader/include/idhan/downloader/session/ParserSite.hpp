#pragma once

#include <ada.h>
#include <map>
#include <memory>
#include <optional>
#include <string>

#include "idhan/downloader/bindings/fetch/NetworkContext.hpp"
#include "idhan/downloader/bindings/reflect/Method.hpp"
#include "idhan/downloader/handles/JSObject.hpp"

namespace idhan::downloader
{

class ParserHost;

class ParserSite
{
	std::shared_ptr< ParserHost > m_host;
	std::string m_parser;
	ada::url_aggregator m_origin;
	std::map< std::string, std::string > m_cookies {};
	std::optional< std::string > m_authorization {};
	std::shared_ptr< const BrowserCookies > m_browser_cookies {};

  public:

	ParserSite( std::shared_ptr< ParserHost > host, std::string parser, ada::url_aggregator origin );

	[[= js::Method( "setCookie" )]] js::JSValueHandle setCookie(
		const js::JSObject& receiver,
		std::string name,
		std::string value );

	[[= js::Method( "setBasicAuth" )]] js::JSValueHandle setBasicAuth(
		const js::JSObject& receiver,
		std::string username,
		std::string password );

	void storeCookie( std::string name, std::string value );
	void setBrowserCookies( std::vector< BrowserCookie > cookies );
	void authorize( network::NetworkContext::Request& request ) const;

	[[nodiscard]] const std::shared_ptr< ParserHost >& host() const noexcept { return m_host; }

	[[nodiscard]] const std::string& parser() const noexcept { return m_parser; }

	[[nodiscard]] const ada::url_aggregator& origin() const noexcept { return m_origin; }
};

} // namespace idhan::downloader
