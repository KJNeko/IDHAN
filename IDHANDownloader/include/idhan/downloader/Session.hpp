#pragma once

#include <folly/CancellationToken.h>
#include <folly/Try.h>
#include <folly/coro/Baton.h>

#include <atomic>
#include <cstddef>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <string>

#include "Downloader.hpp"
#include "session/SessionRequests.hpp"

namespace idhan::downloader
{

using SessionCompletion = std::move_only_function< folly::coro::Task<>( folly::Try< bool > ) >;

enum class SessionSource
{
	root,
	follow
};

struct SessionEntry
{
	std::string url;
	std::shared_ptr< ParserHost > host;
	SessionCompletion complete;
	SessionSource source;
	bool started {};
	std::optional< RoutedURL > routed {};
	std::optional< GeneratorInvocation > generator {};
	std::move_only_function< folly::coro::Task< bool >() > start {};
	std::optional< UrlImport > url_import {};
};

struct ParserQueue;

class Session
{
  public:

	using Completion = SessionCompletion;
	using Source = SessionSource;

  private:

	Downloader m_downloader;
	UnmatchedURL m_unmatched;
	std::deque< SessionEntry > m_incoming;
	folly::coro::Baton m_ready;
	bool m_draining {};
	std::atomic_bool m_start_roots { true };
	folly::CancellationSource m_import_cancellation {};

	[[nodiscard]] bool canStart( const SessionEntry& entry ) const noexcept;
	folly::coro::Task<> enqueueOnExecutor( SessionEntry entry );
	folly::coro::Task<> drainOnExecutor();
	folly::coro::Task<> runQueue( const ParserScript* parser, ParserQueue& queue, std::size_t& running );

  public:

	explicit Session( Downloader downloader, UnmatchedURL unmatched = UnmatchedURL::return_unhandled );

	[[nodiscard]] folly::coro::Task<> enqueue(
		std::string url,
		std::shared_ptr< ParserHost > host,
		Completion complete,
		Source source = Source::root );
	[[nodiscard]] folly::coro::Task<> enqueue(
		GeneratorInvocation generator,
		std::shared_ptr< ParserHost > host,
		Completion complete,
		Source source = Source::root );
	[[nodiscard]] folly::coro::Task<> enqueue( SessionEntry entry );
	void pushOnExecutor( SessionEntry entry );

	[[nodiscard]] bool hasIncomingOnExecutor() const noexcept { return !m_incoming.empty(); }

	[[nodiscard]] folly::coro::Task<> drain();
	void stopStartingRoots() noexcept;
};

} // namespace idhan::downloader
