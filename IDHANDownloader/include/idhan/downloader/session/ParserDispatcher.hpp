#pragma once

#include <folly/coro/Baton.h>
#include <folly/coro/Task.h>
#include <json/json.h>

#include <ada.h>
#include <exception>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "idhan/downloader/ParserInstance.hpp"
#include "idhan/downloader/manifest/ParserManifest.hpp"

namespace idhan::downloader
{

class ParserHost;
class ParserSite;

struct ParserInvocation
{
	ada::url_aggregator url;
	ada::url_aggregator domain;
	std::optional< std::string > url_class {};
	Json::Value options { Json::objectValue };
};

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
	std::vector< URLClass > m_url_classes;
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
		const ParserDispatchSite& site,
		std::string method,
		js::JSValueHandle input,
		js::JSValueHandle session );
	[[nodiscard]] std::optional< URLMatch > matchUrl( const ParserInvocation& invocation );
	[[nodiscard]] const ParserHandler* handlerFor( const URLMatch& match ) const;

  public:

	ParserDispatcher(
		std::shared_ptr< ParserInstance > parser,
		std::vector< URLClass > url_classes,
		std::shared_ptr< ParserHost > host );

	ParserDispatcher( const ParserDispatcher& ) = delete;
	ParserDispatcher& operator=( const ParserDispatcher& ) = delete;

	[[nodiscard]] const ParserManifest& manifest() const noexcept { return m_manifest; }

	folly::coro::Task< bool > run( ParserInvocation invocation );
	folly::coro::Task< std::optional< DiscoveredSite > > discover( ada::url_aggregator url, Json::Value options );
};

} // namespace idhan::downloader
