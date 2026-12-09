#pragma once
#include <folly/coro/Baton.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "idhan/http/json/ValidatedJson.hpp"
#include "idhan/runtime/Task.hpp"

namespace idhan::http
{
class SSEEventHub;

[[nodiscard]] std::string_view streamOf( std::string_view type );

struct SSEEvent
{
	enum class Kind
	{
		snapshot,
		update,
		keepalive,
		shutdown
	};
	Kind kind;
	std::string type;
	std::string entity;
	std::optional< ValidatedJson > data;
	std::uint64_t sequence;
	std::optional< std::string > session {};
};

struct SSEInitialEvent
{
	std::string type;
	std::string entity;
	ValidatedJson data;
	std::optional< std::string > session {};
};

struct SSEPublishOptions
{
	bool retain_snapshot { true };
	bool coalesce { true };
	std::optional< std::string > session {};
};

struct SSESubscriber
{
	std::vector< std::string > streams;
	std::vector< std::string > session_ids;
	std::vector< SSEEvent > pending;
	std::size_t pending_update_bytes { 0 };
	bool closed { false };
	folly::coro::Baton readable;

	SSESubscriber() noexcept :
	  streams {},
	  session_ids {},
	  pending {},
	  pending_update_bytes { 0 },
	  closed { false },
	  readable {}
	{}
};

class SSESubscription
{
	std::shared_ptr< SSESubscriber > m_subscriber;
	SSEEventHub* m_hub {};
	friend class SSEEventHub;
	explicit SSESubscription( SSEEventHub&, std::shared_ptr< SSESubscriber > );

  public:

	SSESubscription( SSESubscription&& ) noexcept;
	SSESubscription& operator=( SSESubscription&& ) noexcept;
	SSESubscription( const SSESubscription& ) = delete;
	SSESubscription& operator=( const SSESubscription& ) = delete;
	~SSESubscription();
	[[nodiscard]] runtime::Task< std::optional< SSEEvent > > next();
	void close() noexcept;
	[[nodiscard]] std::uint64_t checkpoint();
	void prependSnapshots(
		std::vector< SSEInitialEvent > snapshots,
		std::uint64_t checkpoint,
		std::optional< std::string_view > replaced_stream = std::nullopt );
};

class SSEEventHub
{
	friend class SSESubscription;

	struct StoredSnapshot
	{
		ValidatedJson data;
		std::optional< std::string > session {};
	};

	std::mutex m_mutex;
	std::vector< std::shared_ptr< SSESubscriber > > m_subscribers;
	std::unordered_map< std::string, StoredSnapshot > m_snapshots;
	std::uint64_t m_sequence { 0 };
	bool m_shutdown { false };

	void enqueue( SSESubscriber& subscriber, SSEEvent event, bool coalesce );

  public:

	static constexpr std::size_t max_pending_update_bytes { 8 * 1024 * 1024 };

	SSEEventHub();
	~SSEEventHub();
	[[nodiscard]] SSESubscription subscribeEvents(
		std::vector< std::string > streams,
		std::vector< SSEInitialEvent > initial_events = {},
		bool include_stored_snapshots = true,
		std::vector< std::string > session_ids = {} );
	[[nodiscard]] bool hasSubscribersFor( std::string_view type );
	void publish( std::string type, std::string entity, ValidatedJson data, SSEPublishOptions options = {} );
	void remove( std::string type, std::string entity, std::optional< ValidatedJson > removal = {} );
	void heartbeat();

	static void heartbeatAll();
	void shutdown();
};
} // namespace idhan::http
