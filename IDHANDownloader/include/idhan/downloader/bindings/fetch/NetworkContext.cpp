#include "NetworkContext.hpp"

#include <folly/CancellationToken.h>
#include <folly/OperationCancelled.h>
#include <folly/Range.h>
#include <folly/coro/Baton.h>
#include <folly/io/async/AsyncTimeout.h>
#include <folly/io/async/EventHandler.h>
#include <spdlog/spdlog.h>

#include <ada.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <exception>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#include "HttpSyntax.hpp"
#include "idhan/downloader/URLHostname.hpp"
#include "idhan/millisecondsSince.hpp"

namespace idhan::network
{

class NetworkContext::CurlGlobal
{
  public:

	CurlGlobal()
	{
		const auto status { curl_global_init( CURL_GLOBAL_DEFAULT ) };

		if ( status != CURLE_OK ) throw std::runtime_error { curl_easy_strerror( status ) };

		if ( ( curl_version_info( CURLVERSION_NOW )->features & CURL_VERSION_ASYNCHDNS ) == 0 )
		{
			curl_global_cleanup();
			throw std::runtime_error { "NetworkContext requires libcurl with asynchronous DNS" };
		}
	}

	~CurlGlobal() { curl_global_cleanup(); }
};

static constexpr long too_many_requests { 429 };
static constexpr std::chrono::seconds first_backoff { 1 };
static constexpr std::chrono::seconds longest_backoff { 60 };
static constexpr std::chrono::seconds longest_retry_after { std::chrono::years { 1 } };
static constexpr unsigned max_timeout_retries { 3 };
static constexpr std::chrono::seconds lane_linger { 60 };

static std::int64_t curlMilliseconds( CURL* easy, const CURLINFO info )
{
	curl_off_t microseconds {};
	if ( curl_easy_getinfo( easy, info, &microseconds ) != CURLE_OK ) return -1;

	return microseconds / 1000;
}

static std::string_view curlHttpVersion( CURL* easy )
{
	long version {};
	if ( curl_easy_getinfo( easy, CURLINFO_HTTP_VERSION, &version ) != CURLE_OK ) return "unknown";

	switch ( version )
	{
		case CURL_HTTP_VERSION_1_0:
			return "HTTP/1.0";
		case CURL_HTTP_VERSION_1_1:
			return "HTTP/1.1";
		case CURL_HTTP_VERSION_2_0:
			return "HTTP/2";
		case CURL_HTTP_VERSION_3:
			return "HTTP/3";
		default:
			return "unknown";
	}
}

static std::int64_t curlConnectionId( CURL* easy )
{
	curl_off_t connection {};
	if ( curl_easy_getinfo( easy, CURLINFO_CONN_ID, &connection ) != CURLE_OK ) return -1;

	return connection;
}

static void logResponseTiming(
	CURL* easy,
	const long status,
	const std::string_view method,
	const std::string_view url )
{
	if ( !spdlog::should_log( spdlog::level::debug ) ) return;

	char* address { nullptr };
	if ( curl_easy_getinfo( easy, CURLINFO_PRIMARY_IP, &address ) != CURLE_OK ) address = nullptr;

	spdlog::debug(
		"Received HTTP {} for {} {} from {} over {} on connection {}: DNS done at {} ms, connected at {} ms, TLS done "
		"at {} ms, request sent at {} ms, first byte at {} ms",
		status,
		method,
		url,
		address ? address : "unknown address",
		curlHttpVersion( easy ),
		curlConnectionId( easy ),
		curlMilliseconds( easy, CURLINFO_NAMELOOKUP_TIME_T ),
		curlMilliseconds( easy, CURLINFO_CONNECT_TIME_T ),
		curlMilliseconds( easy, CURLINFO_APPCONNECT_TIME_T ),
		curlMilliseconds( easy, CURLINFO_PRETRANSFER_TIME_T ),
		curlMilliseconds( easy, CURLINFO_STARTTRANSFER_TIME_T ) );
}

std::shared_ptr< NetworkContext::CurlGlobal > NetworkContext::curlGlobal()
{
	static const auto global { std::make_shared< CurlGlobal >() };
	return global;
}

struct CurlHeaderListDeleter
{
	void operator()( curl_slist* list ) const noexcept { curl_slist_free_all( list ); }
};

struct CurlEasyDeleter
{
	void operator()( CURL* easy ) const noexcept { curl_easy_cleanup( easy ); }
};

static bool sendsBody( const std::string_view method )
{
	return method != "GET" && method != "HEAD";
}

bool NetworkContext::Request::hasHeader( const std::string_view name ) const
{
	return std::ranges::any_of(
		headers, [ name ]( const auto& header ) { return equalsIgnoreCase( header.first, name ); } );
}

static bool appendHeaderLine( std::unique_ptr< curl_slist, CurlHeaderListDeleter >& list, const std::string& line )
{
	auto* appended { curl_slist_append( list.get(), line.c_str() ) };
	if ( !appended ) return false;

	if ( appended != list.get() ) list.reset( appended );

	return true;
}

struct NetworkContext::Transfer
{
	Transfer( const BandwidthObserver& observer, std::string url, std::string host ) :
	  bandwidth( observer ),
	  hostname( std::move( host ) ),
	  response { .url = std::move( url ) }
	{}

	// Decide before publishing headers. A retry must never expose its intermediate body.
	[[nodiscard]] std::optional< std::chrono::milliseconds > retryDelay()
	{
		auto rule { std::ranges::find( retries, response.status, &HostLaneRetry::code ) };
		if ( rule != retries.end() )
		{
			if ( rule->count == 0 ) return std::nullopt;

			--rule->count;
			return rule->wait;
		}

		if ( response.status == too_many_requests && retry_rate_limit ) return std::chrono::milliseconds::zero();

		return std::nullopt;
	}

	void observe( const NetworkSample sample ) const noexcept
	try
	{
		if ( bandwidth ) bandwidth( hostname, sample );
	}
	catch ( ... )
	{
		// Accounting failures must not interrupt a download.
	}

	const BandwidthObserver& bandwidth;
	std::string hostname;
	std::string method { "GET" };
	std::vector< std::byte > body {};
	Response response;
	std::unique_ptr< curl_slist, CurlHeaderListDeleter > headers {};
	std::optional< std::string > user_agent {};
	bool preserve_user_agent {};
	std::unique_ptr< CURL, CurlEasyDeleter > easy {};
	folly::coro::Baton headers_ready {};
	CURLcode header_result { CURLE_OK };
	bool headers_sent {};
	bool deferred {};
	std::string lane {};
	std::chrono::steady_clock::time_point queued {};
	std::chrono::steady_clock::time_point started {};
	bool retry_rate_limit {};
	std::vector< HostLaneRetry > retries {};
	std::optional< std::chrono::milliseconds > retry_wait {};
	unsigned timeout_retries { max_timeout_retries };
	downloader::ProgressObserver progress {};
	std::string request_id;
	std::string request_url;
	bool file_download {};
	bool encoded_body {};
	bool finished {};
	Json::UInt64 received {};
	Json::UInt64 sampled_bytes {};
	std::chrono::steady_clock::time_point sampled {};

	void report( const std::string_view event, const CURLcode result = CURLE_OK ) const noexcept
	{
		if ( !progress ) return;

		try
		{
			Json::Value data { Json::objectValue };
			data[ "request_id" ] = request_id;
			if ( event == "item.request.started" )
			{
				data[ "method" ] = method;
				data[ "url" ] = request_url;
				data[ "file_download" ] = file_download;
			}
			if ( event == "item.request.responded" ) data[ "status" ] = static_cast< Json::Int64 >( response.status );

			if ( event == "item.request.progress" )
			{
				data[ "bytes_received" ] = received;
				curl_off_t length {};
				if ( !encoded_body
				     && curl_easy_getinfo( easy.get(), CURLINFO_CONTENT_LENGTH_DOWNLOAD_T, &length ) == CURLE_OK
				     && length >= 0 )
					data[ "total_bytes" ] = static_cast< Json::UInt64 >( length );

				if ( file_download )
				{
					const auto elapsed {
						std::chrono::duration< double >( std::chrono::steady_clock::now() - sampled )
					};
					data[ "bytes_per_second" ] = static_cast< double >( received - sampled_bytes ) / elapsed.count();
				}
			}
			if ( event == "item.request.finished" )
			{
				if ( response.status ) data[ "status" ] = static_cast< Json::Int64 >( response.status );
				data[ "outcome" ] = result == CURLE_OK                  ? "completed" :
				                    result == CURLE_ABORTED_BY_CALLBACK ? "canceled" :
				                                                          "failed";
			}
			downloader::notifyProgress( progress, event, std::move( data ) );
		}
		catch ( ... )
		{}
	}

	void reportBytes( const std::size_t length ) noexcept
	{
		if ( !progress ) return;

		received += length;
		const auto now { std::chrono::steady_clock::now() };
		if ( now - sampled < std::chrono::seconds { 1 } ) return;

		report( "item.request.progress" );
		sampled = now;
		sampled_bytes = received;
	}

	std::optional< std::chrono::seconds > retry_after {};
};

struct NetworkContext::HostLane final : folly::AsyncTimeout
{
	using Clock = std::chrono::steady_clock;

	NetworkContext& owner;
	std::string key;
	std::string hostname;
	HostLanePolicy policy;
	std::deque< std::shared_ptr< Transfer > > waiting {};
	std::deque< Clock::time_point > starts {};
	std::uint32_t active {};
	Clock::time_point paused_until {};
	Clock::time_point last_used {};
	Clock::duration backoff {};

	HostLane( NetworkContext& context, std::string lane_key, std::string host, const HostLanePolicy& lane_policy ) :
	  AsyncTimeout( context.loop() ),
	  owner( context ),
	  key( std::move( lane_key ) ),
	  hostname( std::move( host ) ),
	  policy( lane_policy )
	{}

	void timeoutExpired() noexcept override { owner.advance( *this ); }

	[[nodiscard]] bool saturated() const { return active >= policy.concurrency; }

	[[nodiscard]] Clock::time_point readyAt( const Clock::time_point now ) const
	{
		auto ready { std::max( now, paused_until ) };
		if ( !policy.rate ) return ready;

		const auto& rate { *policy.rate };
		if ( starts.size() >= rate.requests )
			ready = std::max( ready, starts[ starts.size() - rate.requests ] + rate.window );

		if ( !rate.spread ) return ready;

		if ( starts.empty() ) return ready;

		const Clock::duration window { rate.window };
		const auto requests { static_cast< Clock::rep >( rate.requests ) };
		const Clock::duration interval { ( window.count() + requests - 1 ) / requests };
		return std::max( ready, starts.back() + interval );
	}

	void claim( const Clock::time_point now )
	{
		last_used = now;
		if ( !policy.rate ) return;

		starts.push_back( now );
		while ( starts.size() > policy.rate->requests ) starts.pop_front();
	}

	[[nodiscard]] Clock::time_point idleAt() const
	{
		const auto idle { std::max( paused_until, last_used + lane_linger ) };
		if ( !policy.rate ) return idle;

		if ( starts.empty() ) return idle;

		return std::max( idle, starts.back() + policy.rate->window );
	}

	[[nodiscard]] bool retriesRateLimits() const { return backoff < longest_backoff; }

	void rateLimited( const Clock::time_point now, const std::optional< std::chrono::seconds > retry_after )
	{
		if ( now < paused_until )
		{
			if ( retry_after ) paused_until = std::max( paused_until, now + *retry_after );

			return;
		}

		backoff = std::clamp< Clock::duration >( backoff * 2, first_backoff, longest_backoff );
		paused_until = now + ( retry_after ? Clock::duration { *retry_after } : backoff );
	}

	void succeeded( const Clock::time_point started )
	{
		if ( started < paused_until ) return;

		backoff = Clock::duration::zero();
	}

	[[nodiscard]] bool wakeAfter( const Clock::duration delay )
	{
		using namespace std::chrono_literals;
		const auto wait { std::clamp( std::chrono::ceil< std::chrono::milliseconds >( delay ), 1ms, 3600000ms ) };
		return scheduleTimeout( wait );
	}
};

struct NetworkContext::Socket final : folly::EventHandler
{
	NetworkContext& owner;
	curl_socket_t fd;

	Socket( NetworkContext& context, curl_socket_t socket ) :
	  EventHandler( context.loop(), folly::NetworkSocket { socket } ),
	  owner( context ),
	  fd( socket )
	{}

	void handlerReady( std::uint16_t events ) noexcept override
	{
		int ready {};
		if ( events & READ ) ready |= CURL_CSELECT_IN;

		if ( events & WRITE ) ready |= CURL_CSELECT_OUT;

		owner.drive( fd, ready );
	}
};

struct NetworkContext::Timer final : folly::AsyncTimeout
{
	NetworkContext& owner;

	explicit Timer( NetworkContext& context ) : AsyncTimeout( context.loop() ), owner( context ) {}

	void timeoutExpired() noexcept override { owner.drive( CURL_SOCKET_TIMEOUT, 0 ); }
};

NetworkContext::NetworkContext() : NetworkContext( ConnectionLimits {} )
{}

NetworkContext::NetworkContext( const ConnectionLimits limits ) :
  m_global( curlGlobal() ),
  m_connection_limits( limits )
{
	if ( limits.per_host < 0 ) throw std::invalid_argument { "Negative per-host connection limit" };

	if ( limits.total < 0 ) throw std::invalid_argument { "Negative total connection limit" };

	CURLMcode result { CURLM_OK };
	loop()->runImmediatelyOrRunInEventBaseThreadAndWait(
		[ & ]
		{
			try
			{
				m_timer = std::make_unique< Timer >( *this );
			}
			catch ( ... )
			{
				result = CURLM_OUT_OF_MEMORY;
				return;
			}

			m_multi = curl_multi_init();

			if ( !m_multi )
			{
				result = CURLM_OUT_OF_MEMORY;
				m_timer.reset();
				return;
			}

			result = configure( limits );

			if ( result != CURLM_OK ) close( CURLE_FAILED_INIT );
		} );

	if ( result != CURLM_OK ) throw std::runtime_error { curl_multi_strerror( result ) };
}

folly::EventBase* NetworkContext::loop()
{
	return m_event_base.getEventBase();
}

template < typename Work >
void NetworkContext::runOnLoop( Work&& work )
{
	std::exception_ptr failure;
	loop()->runImmediatelyOrRunInEventBaseThreadAndWait(
		[ &work, &failure ]
		{
			try
			{
				std::forward< Work >( work )();
			}
			catch ( ... )
			{
				failure = std::current_exception();
			}
		} );
	if ( failure ) std::rethrow_exception( failure );
}

CURLMcode NetworkContext::configure( ConnectionLimits limits )
{
	auto result { curl_multi_setopt( m_multi, CURLMOPT_SOCKETFUNCTION, &updateSocket ) };
	if ( result != CURLM_OK ) return result;

	result = curl_multi_setopt( m_multi, CURLMOPT_SOCKETDATA, this );
	if ( result != CURLM_OK ) return result;

	result = curl_multi_setopt( m_multi, CURLMOPT_TIMERFUNCTION, &updateTimer );
	if ( result != CURLM_OK ) return result;

	result = curl_multi_setopt( m_multi, CURLMOPT_TIMERDATA, this );
	if ( result != CURLM_OK ) return result;

	result = curl_multi_setopt( m_multi, CURLMOPT_MAX_HOST_CONNECTIONS, limits.per_host );
	if ( result != CURLM_OK ) return result;

	return curl_multi_setopt( m_multi, CURLMOPT_MAX_TOTAL_CONNECTIONS, limits.total );
}

int NetworkContext::updateSocket( CURL*, curl_socket_t fd, const int action, void* data, void* ) noexcept
{
	auto& self { *static_cast< NetworkContext* >( data ) };

	if ( action == CURL_POLL_REMOVE )
	{
		self.m_sockets.erase( fd );
		return 0;
	}

	try
	{
		auto& socket { self.m_sockets[ fd ] };

		if ( !socket ) socket = std::make_unique< Socket >( self, fd );

		if ( action == CURL_POLL_NONE )
		{
			socket->unregisterHandler();
			return 0;
		}

		std::uint16_t events { folly::EventHandler::PERSIST };
		if ( action & CURL_POLL_IN ) events |= folly::EventHandler::READ;

		if ( action & CURL_POLL_OUT ) events |= folly::EventHandler::WRITE;

		return socket->registerHandler( events ) ? 0 : -1;
	}
	catch ( ... )
	{
		return -1;
	}
}

int NetworkContext::updateTimer( CURLM*, long delay_ms, void* data ) noexcept
{
	auto& timeout { *static_cast< NetworkContext* >( data )->m_timer };

	if ( delay_ms < 0 )
	{
		timeout.cancelTimeout();
		return 0;
	}

	return timeout.scheduleTimeout( std::chrono::milliseconds { delay_ms } ) ? 0 : -1;
}

std::size_t NetworkContext::writeBody( char* bytes, std::size_t size, std::size_t count, void* data ) noexcept
{
	auto& transfer { *static_cast< Transfer* >( data ) };
	const auto length { size * count };
	if ( length == 0 ) return 0;

	transfer.observe( { .bytes = length } );
	try
	{
		const auto chunk { std::as_bytes( std::span { bytes, length } ) };
		if ( !transfer.response.body->push( chunk ) ) return 0;

		transfer.reportBytes( length );
		return length;
	}
	catch ( ... )
	{
		return 0;
	}
}

std::size_t NetworkContext::writeHeader( char* bytes, std::size_t size, std::size_t count, void* data ) noexcept
{
	auto& transfer { *static_cast< Transfer* >( data ) };
	const std::string_view line { bytes, size * count };
	if ( transfer.headers_sent ) return line.size();

	if ( line == "\r\n" || line == "\n" )
	{
		const auto info { curl_easy_getinfo( transfer.easy.get(), CURLINFO_RESPONSE_CODE, &transfer.response.status ) };
		if ( info != CURLE_OK ) return 0;

		if ( transfer.response.status == too_many_requests )
		{
			curl_off_t retry_after {};
			const auto retry_info { curl_easy_getinfo( transfer.easy.get(), CURLINFO_RETRY_AFTER, &retry_after ) };
			if ( retry_info != CURLE_OK ) return 0;

			if ( retry_after > 0 )
				transfer.retry_after = std::min( std::chrono::seconds { retry_after }, longest_retry_after );
		}

		if ( transfer.response.status >= 200 || transfer.response.status == 101 )
		{
			transfer.retry_wait = transfer.retryDelay();
			if ( transfer.retry_wait ) return 0;

			logResponseTiming( transfer.easy.get(), transfer.response.status, transfer.method, transfer.response.url );
			transfer.encoded_body =
				transfer.progress
			    && std::ranges::any_of(
					transfer.response.headers,
					[]( const auto& header ) { return equalsIgnoreCase( header.first, "Content-Encoding" ); } );
			transfer.headers_sent = true;
			transfer.report( "item.request.responded" );
			transfer.headers_ready.post();
		}
		return line.size();
	}

	try
	{
		if ( !line.starts_with( "HTTP/" ) )
		{
			const auto separator { line.find( ':' ) };
			if ( separator == std::string_view::npos ) return line.size();

			const auto value { trimHttpWhitespace( line.substr( separator + 1 ) ) };
			transfer.response.headers.emplace_back( line.substr( 0, separator ), value );
			return line.size();
		}

		transfer.response.headers.clear();
		const auto version_end { line.find( ' ' ) };
		if ( version_end == std::string_view::npos ) return line.size();

		const auto status_end { line.find( ' ', version_end + 1 ) };
		auto& status_text { transfer.response.status_text };
		status_text.clear();
		if ( status_end != std::string_view::npos )
		{
			const auto reason { line.substr( status_end + 1 ) };
			status_text.assign( reason.substr( 0, reason.find_first_of( "\r\n" ) ) );
		}

		return line.size();
	}
	catch ( ... )
	{
		return 0;
	}
}

CURLcode NetworkContext::configure( Transfer& transfer )
{
	auto* easy { transfer.easy.get() };
	auto result { curl_easy_setopt( easy, CURLOPT_URL, transfer.response.url.c_str() ) };
	if ( result != CURLE_OK ) return result;

	result = curl_easy_setopt( easy, CURLOPT_PROTOCOLS_STR, "http,https" );
	if ( result != CURLE_OK ) return result;

	if ( transfer.method == "HEAD" )
	{
		result = curl_easy_setopt( easy, CURLOPT_NOBODY, 1L );
		if ( result != CURLE_OK ) return result;
	}

	if ( sendsBody( transfer.method ) )
	{
		static constexpr char empty_body[] { "" };
		const void* body { transfer.body.empty() ? static_cast< const void* >( empty_body ) : transfer.body.data() };
		const auto body_size { static_cast< curl_off_t >( transfer.body.size() ) };
		result = curl_easy_setopt( easy, CURLOPT_POSTFIELDSIZE_LARGE, body_size );
		if ( result != CURLE_OK ) return result;

		result = curl_easy_setopt( easy, CURLOPT_POSTFIELDS, body );
		if ( result != CURLE_OK ) return result;
	}

	if ( sendsBody( transfer.method ) && transfer.method != "POST" )
	{
		result = curl_easy_setopt( easy, CURLOPT_CUSTOMREQUEST, transfer.method.c_str() );
		if ( result != CURLE_OK ) return result;
	}

	if ( transfer.headers )
	{
		result = curl_easy_setopt( easy, CURLOPT_HTTPHEADER, transfer.headers.get() );
		if ( result != CURLE_OK ) return result;
	}

	result = curl_easy_setopt( easy, CURLOPT_NOSIGNAL, 1L );
	if ( result != CURLE_OK ) return result;

	result = curl_easy_setopt( easy, CURLOPT_CONNECTTIMEOUT, 30L );
	if ( result != CURLE_OK ) return result;

	result = curl_easy_setopt( easy, CURLOPT_LOW_SPEED_LIMIT, 1L );
	if ( result != CURLE_OK ) return result;

	result = curl_easy_setopt( easy, CURLOPT_LOW_SPEED_TIME, 30L );
	if ( result != CURLE_OK ) return result;

	result = curl_easy_setopt( easy, CURLOPT_SUPPRESS_CONNECT_HEADERS, 1L );
	if ( result != CURLE_OK ) return result;

	result = curl_easy_setopt( easy, CURLOPT_FILETIME, 1L );
	if ( result != CURLE_OK ) return result;

	if ( ( curl_version_info( CURLVERSION_NOW )->features & CURL_VERSION_HTTP2 ) != 0 )
	{
		const long http_version { CURL_HTTP_VERSION_2TLS };
		result = curl_easy_setopt( easy, CURLOPT_HTTP_VERSION, http_version );
		if ( result != CURLE_OK ) return result;
	}

	result = curl_easy_setopt( easy, CURLOPT_BUFFERSIZE, static_cast< long >( IDHAN_DOWNLOAD_BUFFER_BYTES ) );
	if ( result != CURLE_OK ) return result;

	result = curl_easy_setopt( easy, CURLOPT_WRITEFUNCTION, &writeBody );
	if ( result != CURLE_OK ) return result;

	result = curl_easy_setopt( easy, CURLOPT_WRITEDATA, &transfer );
	if ( result != CURLE_OK ) return result;

	result = curl_easy_setopt( easy, CURLOPT_HEADERFUNCTION, &writeHeader );
	if ( result != CURLE_OK ) return result;

	return curl_easy_setopt( easy, CURLOPT_HEADERDATA, &transfer );
}

void NetworkContext::reportStats() const noexcept
{
	if ( !m_stats ) return;

	try
	{
		using namespace std::chrono;
		const auto now { HostLane::Clock::now() };
		const auto timestamp { duration_cast< milliseconds >( system_clock::now().time_since_epoch() ) };
		const auto wallTime = [ now, timestamp ]( const HostLane::Clock::time_point time )
		{ return Json::Int64 { ( timestamp + ceil< milliseconds >( time - now ) ).count() }; };

		Json::Value data;
		data[ "active_requests" ] = Json::UInt64 { m_active.size() };
		data[ "draining" ] = m_draining;
		data[ "connection_limits" ][ "per_host" ] = Json::Int64 { m_connection_limits.per_host };
		data[ "connection_limits" ][ "total" ] = Json::Int64 { m_connection_limits.total };
		data[ "rate_limits" ] = m_host_lanes.rateLimits();
		Json::Value lanes { Json::objectValue };
		std::size_t queued {};
		for ( const auto& [ key, lane ] : m_lanes )
		{
			Json::Value info { describeHostLanePolicy( lane->policy ) };
			info[ "host" ] = lane->hostname;
			info[ "queued" ] = Json::UInt64 { lane->waiting.size() };
			info[ "active" ] = lane->active;
			info[ "saturated" ] = lane->saturated();
			info[ "backoff_ms" ] = Json::Int64 { duration_cast< milliseconds >( lane->backoff ).count() };
			info[ "ready_at_ms" ] = wallTime( lane->readyAt( now ) );
			if ( lane->paused_until > now ) info[ "paused_until_ms" ] = wallTime( lane->paused_until );
			info[ "waiting_request_ids" ] = Json::Value { Json::arrayValue };
			info[ "active_request_ids" ] = Json::Value { Json::arrayValue };
			for ( const auto& request : lane->waiting ) info[ "waiting_request_ids" ].append( request->request_id );

			queued += lane->waiting.size();
			lanes[ key ] = std::move( info );
		}
		for ( const auto& [ easy, transfer ] : m_active )
			if ( lanes.isMember( transfer->lane ) )
				lanes[ transfer->lane ][ "active_request_ids" ].append( transfer->request_id );

		data[ "queued_requests" ] = Json::UInt64 { queued };
		data[ "host_lanes" ] = std::move( lanes );
		downloader::notifyProgress( m_stats, "downloader.stats", std::move( data ) );
	}
	catch ( ... )
	{}
}

void NetworkContext::setBandwidthObserver( BandwidthObserver observer )
{
	runOnLoop( [ this, &observer ] { m_bandwidth = std::move( observer ); } );
}

void NetworkContext::setStatsObserver( downloader::ProgressObserver observer )
{
	runOnLoop(
		[ this, observer = std::move( observer ) ]() mutable
		{
			m_stats = std::move( observer );
			reportStats();
		} );
}

void NetworkContext::enqueue( const std::shared_ptr< Transfer >& transfer ) noexcept
{
	if ( !m_multi )
	{
		finish( transfer, CURLE_FAILED_INIT );
		return;
	}

	try
	{
		auto assignment { m_host_lanes.resolve( transfer->hostname ) };
		const auto user_agent { userAgentFor( *transfer, assignment.policy ) };
		const auto user_agent_line { "User-Agent" + ( user_agent.empty() ? ";" : ": " + user_agent ) };
		if ( !appendHeaderLine( transfer->headers, user_agent_line ) )
		{
			finish( transfer, CURLE_OUT_OF_MEMORY );
			return;
		}

		transfer->lane = std::move( assignment.key );
		auto& lane { m_lanes[ transfer->lane ] };
		if ( !lane )
			lane = std::make_unique< HostLane >( *this, transfer->lane, transfer->hostname, assignment.policy );

		if ( transfer->method == "GET" || transfer->method == "HEAD" )
			transfer->retries = std::move( assignment.policy.retries );

		transfer->queued = HostLane::Clock::now();
		lane->waiting.push_back( transfer );
		reportStats();
		spdlog::debug(
			"Queued {} {} on host lane {} ({} waiting, {} active)",
			transfer->method,
			transfer->response.url,
			transfer->lane,
			lane->waiting.size(),
			lane->active );
		advance( *lane );
		if ( !transfer->easy && !transfer->finished ) transfer->report( "item.request.waiting" );
	}
	catch ( ... )
	{
		finish( transfer, CURLE_OUT_OF_MEMORY );
	}
}

void NetworkContext::advance( HostLane& lane ) noexcept
{
	const auto now { HostLane::Clock::now() };
	if ( m_draining && lane.paused_until > now )
	{
		while ( !lane.waiting.empty() )
		{
			auto transfer { std::move( lane.waiting.front() ) };
			lane.waiting.pop_front();
			reportStats();
			transfer->deferred = true;
			finish( transfer, CURLE_ABORTED_BY_CALLBACK );
		}
	}

	while ( !lane.waiting.empty() )
	{
		if ( lane.saturated() )
		{
			spdlog::debug(
				"Host lane {} is at its concurrency limit of {} with {} waiting",
				lane.key,
				lane.policy.concurrency,
				lane.waiting.size() );
			return;
		}

		const auto ready { lane.readyAt( now ) };
		if ( ready > now )
		{
			const auto delay { std::chrono::duration_cast< std::chrono::milliseconds >( ready - now ) };
			const bool paused { lane.paused_until > now };
			spdlog::debug(
				"Host lane {} holding {} request(s) for {} ms ({})",
				lane.key,
				lane.waiting.size(),
				delay.count(),
				paused ? "rate limit backoff" : "request rate" );
			if ( !lane.wakeAfter( ready - now ) ) abandon( lane );

			return;
		}

		auto transfer { std::move( lane.waiting.front() ) };
		lane.waiting.pop_front();
		lane.claim( now );
		transfer->started = now;
		transfer->retry_rate_limit = lane.retriesRateLimits();
		if ( !start( transfer ) )
		{
			reportStats();
			continue;
		}

		++lane.active;
		reportStats();
		transfer->sampled = now;
		transfer->report( "item.request.transfering" );
		spdlog::debug(
			"Started {} {} after {} ms queued",
			transfer->method,
			transfer->response.url,
			millisecondsSince( transfer->queued ) );
	}

	if ( lane.active != 0 ) return;

	const auto idle { lane.idleAt() };
	if ( idle <= now )
	{
		m_lanes.erase( m_lanes.find( lane.key ) );
		reportStats();
		return;
	}

	if ( !lane.wakeAfter( idle - now ) ) abandon( lane );
}

void NetworkContext::abandon( HostLane& lane ) noexcept
{
	for ( const auto& transfer : lane.waiting ) finish( transfer, CURLE_FAILED_INIT );

	m_lanes.erase( m_lanes.find( lane.key ) );
	reportStats();
}

bool NetworkContext::record( HostLane& lane, const std::shared_ptr< Transfer >& transfer ) noexcept
{
	const auto now { HostLane::Clock::now() };
	if ( transfer->response.status == too_many_requests )
	{
		lane.rateLimited( now, transfer->retry_after );
		const auto pause { std::chrono::duration_cast< std::chrono::milliseconds >( lane.paused_until - now ) };
		spdlog::warn(
			"Host lane {} was rate limited by {} (HTTP {}), pausing for {} ms",
			lane.key,
			transfer->response.url,
			transfer->response.status,
			pause.count() );

		if ( spdlog::should_log( spdlog::level::debug ) )
		{
			const auto retry_after {
				transfer->retry_after ? std::to_string( transfer->retry_after->count() ) : "none"
			};
			const auto backoff { std::chrono::duration_cast< std::chrono::milliseconds >( lane.backoff ) };
			spdlog::debug(
				"Host lane {} rate limit backoff for {} {} (HTTP {}): pause {} ms, usable Retry-After (seconds) {}, "
				"exponential backoff {} ms",
				lane.key,
				transfer->method,
				transfer->response.url,
				transfer->response.status,
				pause.count(),
				retry_after,
				backoff.count() );
		}
	}
	else if ( transfer->headers_sent )
		lane.succeeded( transfer->started );

	if ( transfer->headers_sent || !transfer->retry_wait ) return false;

	lane.paused_until = std::max( lane.paused_until, now + *transfer->retry_wait );
	transfer->retry_wait = {};

	try
	{
		lane.waiting.push_front( transfer );
	}
	catch ( ... )
	{
		return false;
	}

	transfer->easy.reset();
	transfer->retry_after.reset();
	transfer->response.status = 0;
	transfer->response.headers.clear();
	transfer->report( "item.request.waiting" );
	return true;
}

void NetworkContext::cancel( const std::shared_ptr< Transfer >& transfer )
{
	if ( transfer->easy )
	{
		remove( transfer, CURLE_ABORTED_BY_CALLBACK );
		return;
	}

	const auto lane { m_lanes.find( transfer->lane ) };
	if ( lane == m_lanes.end() ) return;

	auto& waiting { lane->second->waiting };
	const auto queued { std::ranges::find( waiting, transfer ) };
	if ( queued == waiting.end() ) return;

	waiting.erase( queued );
	reportStats();
	finish( transfer, CURLE_ABORTED_BY_CALLBACK );
}

bool NetworkContext::start( const std::shared_ptr< Transfer >& transfer ) noexcept
{
	transfer->easy.reset( curl_easy_init() );
	if ( !transfer->easy )
	{
		finish( transfer, CURLE_OUT_OF_MEMORY );
		return false;
	}

	const auto result { configure( *transfer ) };
	if ( result != CURLE_OK )
	{
		finish( transfer, result );
		return false;
	}

	auto* easy { transfer->easy.get() };
	try
	{
		m_active.emplace( easy, transfer );
	}
	catch ( ... )
	{
		finish( transfer, CURLE_OUT_OF_MEMORY );
		return false;
	}

	if ( curl_multi_add_handle( m_multi, easy ) != CURLM_OK )
	{
		m_active.erase( easy );
		finish( transfer, CURLE_FAILED_INIT );
		return false;
	}

	return true;
}

void NetworkContext::finish( const std::shared_ptr< Transfer >& transfer, CURLcode result )
{
	if ( std::exchange( transfer->finished, true ) ) return;
	transfer->report( "item.request.finished", result );

	curl_off_t filetime { -1 };
	const bool has_filetime {
		result == CURLE_OK && transfer->easy
		&& curl_easy_getinfo( transfer->easy.get(), CURLINFO_FILETIME_T, &filetime ) == CURLE_OK && filetime >= 0
	};

	std::optional< std::chrono::system_clock::time_point > remote_time {};
	if ( has_filetime ) remote_time = std::chrono::sys_seconds { std::chrono::seconds { filetime } };

	transfer->easy.reset();
	transfer->response.body->finish(
		result == CURLE_OK ? std::string_view {} : curl_easy_strerror( result ), remote_time );
	if ( !transfer->headers_sent )
	{
		transfer->header_result = result == CURLE_OK ? CURLE_WEIRD_SERVER_REPLY : result;
		transfer->headers_ready.post();
	}
}

void NetworkContext::remove( const std::shared_ptr< Transfer >& transfer, CURLcode result )
{
	const bool timed_out { result == CURLE_OPERATION_TIMEDOUT && !transfer->headers_sent };
	const bool repeatable { transfer->method == "GET" || transfer->method == "HEAD" };
	if ( timed_out && repeatable && transfer->timeout_retries > 0 )
	{
		--transfer->timeout_retries;
		transfer->retry_wait = std::chrono::milliseconds::zero();

		spdlog::warn(
			"{} {} timed out, retrying ({} retries left)",
			transfer->method,
			transfer->response.url,
			transfer->timeout_retries );
	}

	const auto elapsed { millisecondsSince( transfer->started ) };
	// Returning zero from the header callback deliberately stops a retryable HTTP response.
	transfer->observe(
		{ .status = transfer->response.status,
		  .duration_ms = elapsed,
		  .failed = result != CURLE_OK && result != CURLE_ABORTED_BY_CALLBACK && !transfer->retry_wait,
		  .canceled = result == CURLE_ABORTED_BY_CALLBACK } );

	spdlog::debug(
		"Transfer {} {} ended ({}) after {} ms",
		transfer->method,
		transfer->response.url,
		curl_easy_strerror( result ),
		elapsed );
	auto* easy { transfer->easy.get() };
	curl_multi_remove_handle( m_multi, easy );
	m_active.erase( easy );
	const auto found { m_lanes.find( transfer->lane ) };
	if ( found == m_lanes.end() )
	{
		reportStats();
		finish( transfer, result );
		return;
	}

	auto& lane { *found->second };
	if ( !record( lane, transfer ) ) finish( transfer, result );

	lane.last_used = HostLane::Clock::now();
	--lane.active;
	reportStats();
	advance( lane );
}

void NetworkContext::drive( curl_socket_t socket, int events ) noexcept
{
	if ( !m_multi ) return;

	int running {};
	if ( curl_multi_socket_action( m_multi, socket, events, &running ) != CURLM_OK )
	{
		close( CURLE_RECV_ERROR );
		return;
	}

	int queued {};
	while ( const auto* message = curl_multi_info_read( m_multi, &queued ) )
	{
		if ( message->msg != CURLMSG_DONE ) continue;

		const auto found { m_active.find( message->easy_handle ) };
		if ( found == m_active.end() ) continue;

		const auto transfer { found->second };
		remove( transfer, message->data.result );
	}
}

void NetworkContext::close( CURLcode result )
{
	if ( !m_multi ) return;

	for ( const auto& [ key, lane ] : m_lanes )
	{
		for ( const auto& transfer : lane->waiting ) finish( transfer, result );
	}

	m_lanes.clear();
	reportStats();

	while ( !m_active.empty() )
	{
		const auto transfer { m_active.begin()->second };
		remove( transfer, result );
	}

	curl_multi_cleanup( m_multi );
	m_multi = nullptr;
	m_sockets.clear();
	m_timer.reset();
}

void NetworkContext::refreshHostLanes()
{
	std::vector< std::string > keys {};
	for ( const auto& [ key, lane ] : m_lanes ) keys.push_back( key );

	for ( const auto& key : keys )
	{
		const auto found { m_lanes.find( key ) };
		if ( found == m_lanes.end() ) continue;

		auto& lane { *found->second };
		lane.policy = m_host_lanes.resolve( lane.hostname ).policy;
		advance( lane );
	}
}

void NetworkContext::setHostLanes( HostLanes lanes )
{
	runOnLoop(
		[ this, &lanes ]
		{
			m_host_lanes = std::move( lanes );
			refreshHostLanes();
			reportStats();
		} );
}

void NetworkContext::addHostLanes( HostLanes lanes )
{
	runOnLoop(
		[ this, &lanes ]
		{
			m_host_lanes.merge( std::move( lanes ) );
			refreshHostLanes();
			reportStats();
		} );
}

void NetworkContext::setUserAgentOverrides( UserAgentOverrides overrides )
{
	loop()->runInEventBaseThreadAlwaysEnqueue( [ this, overrides = std::move( overrides ) ]() mutable
	                                           { m_user_agent_overrides = std::move( overrides ); } );
}

void NetworkContext::setDefaultUserAgent( std::string user_agent )
{
	loop()->runInEventBaseThreadAlwaysEnqueue( [ this, user_agent = std::move( user_agent ) ]() mutable
	                                           { m_default_user_agent = std::move( user_agent ); } );
}

std::optional< std::string > NetworkContext::userAgentOverride( std::string_view hostname ) const
{
	while ( true )
	{
		const auto found { m_user_agent_overrides.find( hostname ) };
		if ( found != m_user_agent_overrides.end() ) return found->second;

		if ( hostname.starts_with( '[' ) ) return std::nullopt;

		const auto dot { hostname.find( '.' ) };
		if ( dot == std::string_view::npos ) return std::nullopt;

		hostname.remove_prefix( dot + 1 );
	}
}

std::string NetworkContext::userAgentFor( const Transfer& transfer, const HostLanePolicy& policy ) const
{
	if ( transfer.preserve_user_agent && transfer.user_agent ) return *transfer.user_agent;
	if ( auto configured { userAgentOverride( transfer.hostname ) } ) return std::move( *configured );

	if ( transfer.user_agent ) return *transfer.user_agent;

	if ( policy.user_agent ) return *policy.user_agent;

	return m_default_user_agent;
}

void NetworkContext::setDraining( const bool draining )
{
	runOnLoop(
		[ this, draining ]
		{
			m_draining = draining;
			reportStats();
			if ( !draining ) return;

			for ( auto lane = m_lanes.begin(); lane != m_lanes.end(); )
			{
				auto& current { *lane->second };
				++lane;
				advance( current );
			}
		} );
}

Json::Value NetworkContext::snapshotHostLanes()
{
	Json::Value state { Json::arrayValue };
	runOnLoop(
		[ this, &state ]
		{
			using namespace std::chrono;
			const auto now { HostLane::Clock::now() };
			const auto wall { duration_cast< milliseconds >( system_clock::now().time_since_epoch() ) };
			const auto timestamp = [ now, wall ]( const HostLane::Clock::time_point time )
			{ return Json::Int64 { ( wall + ceil< milliseconds >( time - now ) ).count() }; };

			for ( const auto& [ key, lane ] : m_lanes )
			{
				Json::Value entry { Json::objectValue };
				entry[ "host" ] = lane->hostname;
				entry[ "idleUntil" ] = timestamp( lane->idleAt() );
				entry[ "lastUsed" ] = timestamp( lane->last_used );
				entry[ "pausedUntil" ] = lane->paused_until > now ? timestamp( lane->paused_until ) : Json::Int64 {};
				entry[ "backoff" ] = Json::Int64 { duration_cast< milliseconds >( lane->backoff ).count() };
				entry[ "starts" ] = Json::Value { Json::arrayValue };
				if ( lane->policy.rate )
				{
					for ( const auto start : lane->starts )
						if ( start + lane->policy.rate->window > now ) entry[ "starts" ].append( timestamp( start ) );
				}

				state.append( std::move( entry ) );
			}
		} );

	return state;
}

void NetworkContext::restoreHostLanes( const Json::Value& state )
{
	if ( !state.isArray() ) throw std::invalid_argument { "Invalid saved downloader host state" };

	runOnLoop(
		[ this, &state ]
		{
			using namespace std::chrono;
			const auto now { HostLane::Clock::now() };
			const auto wall { duration_cast< milliseconds >( system_clock::now().time_since_epoch() ).count() };
			const auto horizon { duration_cast< milliseconds >( longest_retry_after ).count() };
			const auto time = [ now, wall, horizon ]( const Json::Int64 timestamp )
			{
				return now
			         + milliseconds { std::clamp< Json::Int64 >( timestamp, wall - horizon, wall + horizon ) - wall };
			};

			for ( const auto& entry : state )
			{
				if ( !entry.isObject() ) throw std::invalid_argument { "Invalid saved downloader host" };

				const auto& hostname { entry[ "host" ] };
				const auto& idle { entry[ "idleUntil" ] };
				const auto& last_used { entry[ "lastUsed" ] };
				const auto& pause { entry[ "pausedUntil" ] };
				const auto& backoff { entry[ "backoff" ] };
				const auto& starts { entry[ "starts" ] };
				if ( !hostname.isString() || !idle.isInt64() || !last_used.isInt64() || !pause.isInt64()
			         || !backoff.isInt64() || !starts.isArray() )
					throw std::invalid_argument { "Invalid saved downloader host fields" };

				if ( idle.asInt64() <= wall ) continue;

				const auto host { hostname.asString() };
				const auto assignment { m_host_lanes.resolve( host ) };
				if ( m_lanes.contains( assignment.key ) ) continue;

				auto lane { std::make_unique< HostLane >( *this, assignment.key, host, assignment.policy ) };
				lane->last_used = std::min( now, time( last_used.asInt64() ) );
				if ( pause.asInt64() > wall ) lane->paused_until = time( pause.asInt64() );

				lane->backoff = milliseconds { std::clamp< Json::Int64 >(
					backoff.asInt64(), 0, duration_cast< milliseconds >( longest_backoff ).count() ) };
				if ( lane->policy.rate )
				{
					for ( const auto& start : starts )
					{
						if ( !start.isInt64() ) throw std::invalid_argument { "Invalid saved downloader request time" };

						const auto started { std::min( now, time( start.asInt64() ) ) };
						if ( started + lane->policy.rate->window > now ) lane->starts.push_back( started );
					}
				}

				const auto added { m_lanes.emplace( assignment.key, std::move( lane ) ).first };
				advance( *added->second );
			}
			reportStats();
		} );
}

void NetworkContext::shutdown()
{
	runOnLoop( [ this ] { close( CURLE_ABORTED_BY_CALLBACK ); } );
}

folly::coro::Task< std::expected< NetworkContext::Response, std::string > > NetworkContext::get( std::string url )
{
	return request( Request { .url = std::move( url ) } );
}

static std::int64_t unixSeconds()
{
	return std::chrono::floor< std::chrono::seconds >( std::chrono::system_clock::now() ).time_since_epoch().count();
}

static bool usesBrowserCookies( const NetworkContext::Request& request, const ada::url_aggregator& url )
{
	const auto& cookies { request.browser_cookies };
	return cookies && url.get_protocol() == "https:" && url.get_origin() == cookies->origin;
}

static void appendBrowserCookies( NetworkContext::Request& request, const ada::url_aggregator& url )
{
	if ( !usesBrowserCookies( request, url ) ) return;

	auto value { request.browser_cookies->header( url.get_pathname(), unixSeconds() ) };
	if ( value.empty() ) return;

	auto header { std::ranges::find_if(
		request.headers, []( const auto& field ) { return equalsIgnoreCase( field.first, "Cookie" ); } ) };
	if ( header == request.headers.end() )
		request.headers.emplace_back( "Cookie", std::move( value ) );
	else if ( header->second.empty() )
		header->second = std::move( value );
	else
		header->second += "; " + value;
}

static folly::coro::Task<> keepResponseCookies(
	const NetworkContext::Request& request,
	const ada::url_aggregator& url,
	const std::vector< std::pair< std::string, std::string > >& headers )
{
	if ( !usesBrowserCookies( request, url ) ) co_return;

	const auto now { unixSeconds() };
	std::vector< downloader::BrowserCookieUpdate > updates;
	for ( const auto& [ name, value ] : headers )
	{
		if ( !equalsIgnoreCase( name, "Set-Cookie" ) ) continue;

		if ( auto update { downloader::parseSetCookie( value, url, now ) } ) updates.push_back( std::move( *update ) );
	}
	if ( updates.empty() ) co_return;

	auto& cookies { *request.browser_cookies };
	auto changed { cookies.apply( std::move( updates ) ) };
	const auto store { cookies.store() };
	if ( changed.empty() || !store ) co_return;

	const auto count { changed.size() };
	const auto stored { co_await folly::coro::co_awaitTry( store->storeBrowserCookies( std::move( changed ) ) ) };
	if ( stored.hasException() )
	{
		spdlog::warn(
			"Could not store {} refreshed cookie(s) for {}: {}", count, cookies.origin, stored.exception().what() );
		co_return;
	}

	spdlog::debug( "Stored {} refreshed cookie(s) for {}", count, cookies.origin );
}

folly::coro::Task< std::expected< NetworkContext::Response, std::string > > NetworkContext::request( Request request )
{
	const auto& token { co_await folly::coro::co_current_cancellation_token };
	if ( token.isCancellationRequested() ) throw folly::OperationCancelled {};

	const auto parsed_e { ada::parse< ada::url_aggregator >( request.url ) };
	if ( !parsed_e.has_value() ) co_return std::unexpected { std::string { "Invalid request URL" } };

	const auto& parsed { parsed_e.value() };
	const auto hostname { downloader::normalizeHostname( parsed.get_hostname() ) };
	if ( hostname.empty() ) co_return std::unexpected { std::string { "Request URL has no hostname" } };

	const auto referer_count { std::ranges::count_if(
		request.headers, []( const auto& header ) { return equalsIgnoreCase( header.first, "Referer" ); } ) };
	if ( referer_count > 1 ) co_return std::unexpected { std::string { "Multiple Referer headers" } };

	appendBrowserCookies( request, parsed );

	const auto transfer {
		std::make_shared< Transfer >( m_bandwidth, std::string { parsed.get_href() }, std::string { hostname } )
	};
	transfer->method = std::move( request.method );
	transfer->body = std::move( request.body );
	transfer->preserve_user_agent = request.preserve_user_agent;
	std::vector< std::string > header_lines {};
	for ( const auto& [ name, value ] : request.headers )
	{
		if ( equalsIgnoreCase( name, "User-Agent" ) )
		{
			transfer->user_agent = value;
			continue;
		}

		header_lines.push_back( name + ( value.empty() ? ";" : ": " + value ) );
	}

	if ( sendsBody( transfer->method ) && !request.hasHeader( "Content-Type" ) )
		header_lines.emplace_back( "Content-Type:" );

	if ( sendsBody( transfer->method ) && !request.hasHeader( "Expect" ) ) header_lines.emplace_back( "Expect:" );

	for ( const auto& line : header_lines )
	{
		if ( !appendHeaderLine( transfer->headers, line ) )
			co_return std::unexpected { std::string { "Cannot allocate request headers" } };
	}

	const auto context { shared_from_this() };
	const std::weak_ptr< NetworkContext > weak_context { context };
	const std::weak_ptr< Transfer > weak_transfer { transfer };

	transfer->response.body->abort = [ weak_context, weak_transfer ]
	{
		const auto owner { weak_context.lock() };
		const auto active { weak_transfer.lock() };
		if ( !owner || !active ) return;

		owner->loop()->runInEventBaseThreadAlwaysEnqueue( [ self = owner.get(), active ] { self->cancel( active ); } );
	};

	static std::atomic_uint64_t next_request_id {};
	transfer->request_id = std::to_string( ++next_request_id );
	if ( request.progress )
	{
		transfer->request_url = parsed.get_origin() + std::string { parsed.get_pathname() };
		transfer->progress = std::move( request.progress );
		transfer->file_download = request.file_download;
		transfer->report( "item.request.started" );
	}

	loop()->runInEventBaseThreadAlwaysEnqueue( [ this, transfer ] { enqueue( transfer ); } );
	const folly::CancellationCallback cancellation { token, [ body = transfer->response.body ] { body->cancel(); } };
	co_await transfer->headers_ready;

	if ( token.isCancellationRequested() ) throw folly::OperationCancelled {};

	if ( transfer->deferred ) throw RequestDeferred {};

	if ( transfer->header_result != CURLE_OK )
		co_return std::unexpected { std::string { curl_easy_strerror( transfer->header_result ) } };

	auto& response { transfer->response };
	co_await keepResponseCookies( request, parsed, response.headers );

	co_return Response {
		.status = response.status,
		.status_text = std::move( response.status_text ),
		.url = response.url,
		.headers = std::move( response.headers ),
		.body = response.body
	};
}

NetworkContext::~NetworkContext()
{
	shutdown();
}

static std::mutex global_ctx_mutex;
static std::shared_ptr< NetworkContext > global_ctx;

void deinit()
{
	std::shared_ptr< NetworkContext > context;
	{
		const std::lock_guard lock { global_ctx_mutex };
		context = std::exchange( global_ctx, nullptr );
	}

	if ( context ) context->shutdown();
}

std::shared_ptr< NetworkContext > ctx()
{
	const std::lock_guard lock { global_ctx_mutex };
	if ( !global_ctx ) global_ctx = std::make_shared< NetworkContext >();

	return global_ctx;
}

} // namespace idhan::network
