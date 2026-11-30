#pragma once

#include <folly/coro/Task.h>

#include <ada.h>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

#include "InvocationHooks.hpp"
#include "idhan/downloader/bindings/fetch/NetworkContext.hpp"
#include "idhan/downloader/bindings/reflect/Method.hpp"
#include "idhan/downloader/handles/JSObject.hpp"

namespace idhan::js
{
class ImportableFile;
}

namespace idhan::downloader
{

class ParserSite;

class ParserSession
{
	std::shared_ptr< ParserSite > m_site;
	ada::url_aggregator m_url;
	InvocationHooks m_hooks;

	[[nodiscard]] network::NetworkContext::Request requestFor( const js::JSObject& options ) const;

  public:

	ParserSession( std::shared_ptr< ParserSite > site, ada::url_aggregator url, InvocationHooks hooks );

	[[= js::Method( "request" )]] js::JSValueHandle request( js::JSValueHandle options ) const;

	[[= js::Method( "fetch" )]] js::JSValueHandle fetch(
		js::JSValueHandle input,
		std::optional< js::JSValueHandle > init ) const;

	[[= js::Method( "delay" )]] folly::coro::Task<> delay( std::int64_t milliseconds ) const;

	[[= js::Method( "queueFollow" )]] js::JSValueHandle queueFollow( js::JSValueHandle options ) const;

	[[= js::Method( "follow" )]] js::JSValueHandle follow( js::JSValueHandle options ) const;

	[[= js::Method( "downloadFile" )]] js::JSValueHandle downloadFile(
		const js::JSObject& receiver,
		std::string url,
		std::optional< std::string > referer ) const;

	[[= js::Method( "import" )]] js::JSValueHandle importFile(
		std::shared_ptr< js::ImportableFile > file,
		js::JSValueHandle metadata ) const;

	[[= js::Method( "setCookie" )]] js::JSValueHandle setCookie(
		const js::JSObject& receiver,
		std::string name,
		std::string value ) const;

	[[= js::Method( "setBasicAuth" )]] js::JSValueHandle setBasicAuth(
		const js::JSObject& receiver,
		std::string username,
		std::string password ) const;
};

} // namespace idhan::downloader
