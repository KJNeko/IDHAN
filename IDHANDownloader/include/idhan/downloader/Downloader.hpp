#pragma once

#include <folly/CancellationToken.h>

#include <cstddef>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "GeneratorInvocation.hpp"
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

struct DownloaderState;
struct UrlImport;

struct RoutedURL
{
	ada::url_aggregator url;
	std::optional< ParserInfo > parser;
	std::size_t next_discovery {};
	std::shared_ptr< const RegisteredParser > generator_parser {};
	std::optional< GeneratorInvocation > generator {};

	[[nodiscard]] bool unclaimed() const noexcept { return !parser && !generator; }
};

class Downloader
{
	friend class Session;

	std::shared_ptr< DownloaderState > m_state;

	[[nodiscard]] RoutedURL route( std::string_view url ) const;
	[[nodiscard]] RoutedURL route( GeneratorInvocation invocation ) const;
	[[nodiscard]] std::shared_ptr< const RegisteredParser > nextParser( const RoutedURL& routed ) const;
	[[nodiscard]] folly::Executor::KeepAlive< folly::SequencedExecutor > jsExecutor() const;
	[[nodiscard]] folly::coro::Task< bool > runNext(
		RoutedURL& routed,
		const std::shared_ptr< ParserHost >& host,
		UnmatchedURL unmatched ) const;
	[[nodiscard]] folly::coro::Task< bool > runImport(
		std::shared_ptr< ParserHost > host,
		UrlImport job,
		folly::CancellationToken cancellation ) const;

	static folly::coro::Task< bool > runOnExecutor(
		std::shared_ptr< DownloaderState > state,
		std::string url,
		std::shared_ptr< ParserHost > host,
		UnmatchedURL unmatched );

  public:

	Downloader( std::filesystem::path parser_dir, js::JSExecutors executors );
	Downloader( std::shared_ptr< ParserRegistry > registry, js::JSExecutors executors );

	[[nodiscard]] std::shared_ptr< network::NetworkContext > networkContext() const;

	bool learnHost( std::string_view parser, std::string_view origin, std::string_view url_class ) const;

	[[nodiscard]] std::vector< GeneratorInfo > generators() const;
	[[nodiscard]] std::string resolveSite( std::string_view key, std::optional< std::string > site_id ) const;
	[[nodiscard]] GeneratorInvocation resolveGenerator( GeneratorRequest request ) const;
	[[nodiscard]] GeneratorInvocation resolveGenerator(
		std::string_view key,
		GeneratorParameters parameters,
		std::optional< std::string > site_id = std::nullopt ) const;

	[[nodiscard]] URLIdentity identify( std::string_view url ) const;
	[[nodiscard]] std::optional< ParserOAuth > oauthFor( std::string_view parser ) const;

	[[nodiscard]] folly::coro::Task< bool > run(
		std::string url,
		std::shared_ptr< ParserHost > host,
		UnmatchedURL unmatched = UnmatchedURL::return_unhandled ) const;
};

} // namespace idhan::downloader
