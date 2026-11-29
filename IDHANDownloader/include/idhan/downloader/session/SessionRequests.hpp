#pragma once

#include <folly/coro/Task.h>

#include <ada.h>
#include <memory>
#include <string>
#include <string_view>

#include "idhan/downloader/bindings/fetch/NetworkContext.hpp"

namespace idhan::js::fetch
{
class ReadableStream;
}

namespace idhan::downloader
{

struct TextResponse
{
	network::NetworkContext::Response response;
	std::string text;
};

[[nodiscard]] ada::url_aggregator parseHttpUrl( std::string_view url, const ada::url_aggregator* base = nullptr );

void addHeader( network::NetworkContext::Request& request, std::string name, std::string value );

[[nodiscard]] bool hasHeader( const network::NetworkContext::Request& request, std::string_view name );

[[nodiscard]] folly::coro::Task< network::NetworkContext::Response > sendFollowingRedirects(
	network::NetworkContext::Request request,
	std::string user_agent );

[[nodiscard]] folly::coro::Task< TextResponse > requestText(
	network::NetworkContext::Request request,
	std::string user_agent,
	bool allow_errors );

[[nodiscard]] folly::coro::Task< std::shared_ptr< js::fetch::ReadableStream > > openStream(
	network::NetworkContext::Request request,
	std::string user_agent );

} // namespace idhan::downloader
