#pragma once

#include <filesystem>
#include <memory>
#include <string>
#include <string_view>

#include "IDHANJSRuntime.hpp"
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
	struct State;
	struct SessionRun;
	std::shared_ptr< State > m_state;

	static folly::coro::Task< bool > runOnExecutor(
		std::shared_ptr< State > state,
		std::string url,
		std::shared_ptr< ParserHost > host,
		UnmatchedURL unmatched );

  public:

	Downloader( std::filesystem::path parser_dir, js::JSExecutors executors );

	[[nodiscard]] folly::coro::Task<> runSession(
		std::shared_ptr< Session > session,
		std::shared_ptr< ParserHost > host,
		UnmatchedURL unmatched = UnmatchedURL::return_unhandled,
		bool keep_open = false ) const;

	[[nodiscard]] URLIdentity identify( std::string_view url ) const;

	[[nodiscard]] folly::coro::Task< bool > run(
		std::string url,
		std::shared_ptr< ParserHost > host,
		UnmatchedURL unmatched = UnmatchedURL::return_unhandled ) const;
};

} // namespace idhan::downloader
