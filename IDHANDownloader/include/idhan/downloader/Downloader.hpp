#pragma once

#include <cstddef>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "IDHANJSRuntime.hpp"
#include "ParserRegistry.hpp"
#include "URLIdentity.hpp"

namespace idhan::downloader
{

class ParserHost;
class Session;

enum class UnmatchedURL
{
	return_unhandled,
	import_directly
};

class Downloader
{
	friend class Session;

	struct State;

	struct RoutedURL
	{
		ada::url_aggregator url;
		std::optional< ParserInfo > parser;
		std::optional< ada::url_aggregator > discovery_url {};
		std::size_t next_discovery {};
	};

	std::shared_ptr< State > m_state;

	[[nodiscard]] RoutedURL route( std::string_view url ) const;
	[[nodiscard]] const ParserScript* nextParser( const RoutedURL& routed ) const;
	[[nodiscard]] folly::Executor::KeepAlive< folly::SequencedExecutor > jsExecutor() const;
	[[nodiscard]] folly::coro::Task< bool > runNext(
		RoutedURL& routed,
		const std::shared_ptr< ParserHost >& host,
		UnmatchedURL unmatched ) const;

	static folly::coro::Task< bool > runOnExecutor(
		std::shared_ptr< State > state,
		std::string url,
		std::shared_ptr< ParserHost > host,
		UnmatchedURL unmatched );

  public:

	Downloader( std::filesystem::path parser_dir, js::JSExecutors executors );

	[[nodiscard]] URLIdentity identify( std::string_view url ) const;

	[[nodiscard]] folly::coro::Task< bool > run(
		std::string url,
		std::shared_ptr< ParserHost > host,
		UnmatchedURL unmatched = UnmatchedURL::return_unhandled ) const;
};

} // namespace idhan::downloader
