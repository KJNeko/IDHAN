#pragma once

#include <folly/coro/Baton.h>
#include <folly/coro/Task.h>
#include <json/json.h>

#include <ada.h>
#include <exception>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "idhan/downloader/GeneratorInvocation.hpp"
#include "idhan/downloader/ParserInstance.hpp"
#include "idhan/downloader/manifest/ParserManifest.hpp"

namespace idhan::downloader
{

class ParserHost;
class ParserSite;

struct DiscoveredSite
{
	std::string origin;
	std::string url_class;
};

struct ParserDispatchSite
{
	std::shared_ptr< ParserSite > native {};
	js::JSValueHandle object {};
	js::JSValueHandle parser {};
	folly::coro::Baton ready {};
	std::exception_ptr failure {};
};

class ParserDispatcher
{
	using Sites = std::map< std::string, ParserDispatchSite >;

	std::shared_ptr< ParserInstance > m_parser;
	ParserManifest m_manifest;
	std::shared_ptr< ParserHost > m_host;
	Sites m_sites {};

	void construct(
		ParserDispatchSite& site,
		const ada::url_aggregator& domain,
		const Json::Value& options,
		const Json::Value& secrets );
	folly::coro::Task<> configure( ParserDispatchSite& site );
	folly::coro::Task< Sites::iterator > prepare( ada::url_aggregator domain, Json::Value options );
	[[nodiscard]] js::JSValueHandle sessionFor( const ParserDispatchSite& site, const ada::url_aggregator& url ) const;
	folly::coro::Task< js::JSValueHandle > call(
		const ada::url_aggregator& domain,
		Json::Value options,
		const std::string& method,
		const std::optional< ada::url_aggregator >& url,
		const std::function< void( const js::JSObject& input ) >& extend_input = {} );
	folly::coro::Task<> invoke(
		const ParserHandler& handler,
		const URLCaptures& parameters,
		const ada::url_aggregator& domain,
		const std::optional< ada::url_aggregator >& url,
		Json::Value options );

  public:

	ParserDispatcher( std::shared_ptr< ParserInstance > parser, std::shared_ptr< ParserHost > host );

	ParserDispatcher( const ParserDispatcher& ) = delete;
	ParserDispatcher& operator=( const ParserDispatcher& ) = delete;

	[[nodiscard]] const ParserManifest& manifest() const noexcept { return m_manifest; }

	static void validateParameters( const ParserHandler& handler, const URLCaptures& params );
	folly::coro::Task< bool > run( const URLMatch& match, const ada::url_aggregator& domain, Json::Value options );
	folly::coro::Task< bool > run(
		const GeneratorInvocation& invocation,
		const ada::url_aggregator& domain,
		Json::Value options );
	folly::coro::Task< std::optional< DiscoveredSite > > discover( ada::url_aggregator url, Json::Value options );
};

} // namespace idhan::downloader
