#pragma once

#include <folly/CancellationToken.h>
#include <folly/coro/Task.h>
#include <json/json.h>

#include <ada.h>
#include <memory>
#include <string>
#include <string_view>

#include "idhan/downloader/bindings/fetch/NetworkContext.hpp"

namespace idhan::downloader
{

class ParserHost;
struct ImportOutcome;
struct ParserImport;

struct UrlImport
{
	network::NetworkContext::Request request;
	std::string filename;
	Json::Value metadata;
};

struct TextResponse
{
	network::NetworkContext::Response response;
	std::string text;
};

[[nodiscard]] ada::url_aggregator parseHttpUrl( std::string_view url, const ada::url_aggregator* base = nullptr );

void addHeader( network::NetworkContext::Request& request, std::string name, std::string value );

void addDefaultHeader( network::NetworkContext::Request& request, std::string name, std::string value );

[[nodiscard]] folly::coro::Task< TextResponse > requestText(
	std::shared_ptr< network::NetworkContext > network,
	network::NetworkContext::Request request,
	std::string user_agent,
	bool allow_errors );

[[nodiscard]] folly::coro::Task< std::shared_ptr< js::Blob > > downloadBlob(
	std::shared_ptr< network::NetworkContext > network,
	network::NetworkContext::Request request,
	std::string user_agent );

[[nodiscard]] folly::coro::Task< ImportOutcome > importChecked( std::shared_ptr< ParserHost > host, ParserImport file );

[[nodiscard]] folly::coro::Task<> importUrl(
	std::shared_ptr< network::NetworkContext > network,
	std::shared_ptr< ParserHost > host,
	UrlImport job,
	folly::CancellationToken cancellation );

[[nodiscard]] folly::coro::Task<> importDirectUrl(
	std::shared_ptr< network::NetworkContext > network,
	std::shared_ptr< ParserHost > host,
	ada::url_aggregator url );

} // namespace idhan::downloader
