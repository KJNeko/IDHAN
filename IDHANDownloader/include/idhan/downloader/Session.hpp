#pragma once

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

namespace idhan::downloader
{

class Session
{
  public:

	using Completion = std::move_only_function< folly::coro::Task<>( folly::Try< bool > ) >;

	enum class Source
	{
		root,
		follow
	};

  private:

	struct Entry
	{
		std::string url;
		std::shared_ptr< ParserHost > host;
		Completion complete;
		Source source;
		bool started {};
		std::optional< Downloader::RoutedURL > routed {};
	};

	struct ParserQueue
	{
		std::deque< Entry > entries;
		bool running {};
	};

	Downloader m_downloader;
	UnmatchedURL m_unmatched;
	std::deque< Entry > m_incoming;
	folly::coro::Baton m_ready;
	bool m_draining {};
	std::atomic_bool m_start_roots { true };

	[[nodiscard]] bool canStart( const Entry& entry ) const noexcept;
	folly::coro::Task<> enqueueOnExecutor( Entry entry );
	folly::coro::Task<> drainOnExecutor();
	folly::coro::Task<> runQueue( const ParserScript* parser, ParserQueue& queue, std::size_t& running );

  public:

	explicit Session( Downloader downloader, UnmatchedURL unmatched = UnmatchedURL::return_unhandled );

	[[nodiscard]] folly::coro::Task<> enqueue(
		std::string url,
		std::shared_ptr< ParserHost > host,
		Completion complete,
		Source source = Source::root );
	[[nodiscard]] folly::coro::Task<> drain();
	void stopStartingRoots() noexcept;
};

} // namespace idhan::downloader
