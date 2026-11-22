#include "NetworkContext.hpp"

#include <folly/CancellationToken.h>
#include <folly/OperationCancelled.h>
#include <folly/coro/Baton.h>
#include <folly/io/async/AsyncTimeout.h>
#include <folly/io/async/EventHandler.h>

#include <ada.h>
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <deque>
#include <mutex>
#include <span>
#include <stdexcept>
#include <string_view>
#include <utility>

#include "idhan/downloader/URLHostname.hpp"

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

std::shared_ptr< NetworkContext::CurlGlobal > NetworkContext::curlGlobal()
{
	static const auto global { std::make_shared< CurlGlobal >() };
	return global;
}

struct NetworkContext::Transfer
{
	Transfer( std::string url, std::string host ) : hostname( std::move( host ) ) { response.url = std::move( url ); }

	std::string hostname;
	Response response;
	std::unique_ptr< curl_slist, decltype( &curl_slist_free_all ) > headers { nullptr, curl_slist_free_all };
	std::unique_ptr< CURL, decltype( &curl_easy_cleanup ) > easy { nullptr, curl_easy_cleanup };
	folly::coro::Baton headers_ready;
	CURLcode header_result { CURLE_OK };
	bool headers_sent {};
};

struct NetworkContext::DomainQueue final : folly::AsyncTimeout
{
	NetworkContext& owner;
	std::string hostname;
	std::deque< std::shared_ptr< Transfer > > waiting {};

	DomainQueue( NetworkContext& context, const std::string& host ) :
	  AsyncTimeout( context.loop() ),
	  owner( context ),
	  hostname( host )
	{}

	void timeoutExpired() noexcept override { owner.advance( *this ); }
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

NetworkContext::NetworkContext( ConnectionLimits limits ) : m_global( curlGlobal() )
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

int NetworkContext::updateSocket( CURL*, curl_socket_t fd, int action, void* data, void* ) noexcept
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

	try
	{
		const auto chunk { std::as_bytes( std::span { bytes, length } ) };
		switch ( transfer.response.body->push( chunk ) )
		{
			case ResponseBody::PushResult::accepted:
				return length;
			case ResponseBody::PushResult::full:
				return CURL_WRITEFUNC_PAUSE;
			case ResponseBody::PushResult::closed:
				return 0;
		}
		return 0;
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

		if ( transfer.response.status >= 200 || transfer.response.status == 101 )
		{
			transfer.headers_sent = true;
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

			auto value { line.substr( separator + 1 ) };
			const auto first { value.find_first_not_of( " \t\r\n" ) };
			if ( first == std::string_view::npos )
				value = {};
			else
				value = value.substr( first, value.find_last_not_of( " \t\r\n" ) - first + 1 );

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

	if ( ( curl_version_info( CURLVERSION_NOW )->features & CURL_VERSION_HTTP2 ) != 0 )
	{
		result = curl_easy_setopt( easy, CURLOPT_HTTP_VERSION, static_cast< long >( CURL_HTTP_VERSION_2TLS ) );
		if ( result != CURLE_OK ) return result;
	}

	result = curl_easy_setopt( easy, CURLOPT_WRITEFUNCTION, &writeBody );
	if ( result != CURLE_OK ) return result;

	result = curl_easy_setopt( easy, CURLOPT_WRITEDATA, &transfer );
	if ( result != CURLE_OK ) return result;

	result = curl_easy_setopt( easy, CURLOPT_HEADERFUNCTION, &writeHeader );
	if ( result != CURLE_OK ) return result;

	return curl_easy_setopt( easy, CURLOPT_HEADERDATA, &transfer );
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
		auto found { m_domains.find( transfer->hostname ) };
		if ( found != m_domains.end() )
		{
			found->second->waiting.push_back( transfer );
			return;
		}

		auto domain { std::make_unique< DomainQueue >( *this, transfer->hostname ) };
		domain->waiting.push_back( transfer );
		auto& queue { *m_domains.emplace( transfer->hostname, std::move( domain ) ).first->second };
		advance( queue );
	}
	catch ( ... )
	{
		finish( transfer, CURLE_OUT_OF_MEMORY );
	}
}

void NetworkContext::advance( DomainQueue& domain ) noexcept
{
	if ( domain.waiting.empty() )
	{
		m_domains.erase( domain.hostname );
		return;
	}

	using namespace std::chrono_literals;
	if ( !domain.scheduleTimeout( 2s ) )
	{
		for ( const auto& transfer : domain.waiting ) finish( transfer, CURLE_FAILED_INIT );

		m_domains.erase( domain.hostname );
		return;
	}

	auto transfer { std::move( domain.waiting.front() ) };
	domain.waiting.pop_front();
	start( transfer );
}

void NetworkContext::cancel( const std::shared_ptr< Transfer >& transfer )
{
	if ( transfer->easy )
	{
		remove( transfer, CURLE_ABORTED_BY_CALLBACK );
		return;
	}

	const auto domain { m_domains.find( transfer->hostname ) };
	if ( domain == m_domains.end() ) return;

	auto& waiting { domain->second->waiting };
	const auto queued { std::ranges::find( waiting, transfer ) };
	if ( queued == waiting.end() ) return;

	waiting.erase( queued );
	finish( transfer, CURLE_ABORTED_BY_CALLBACK );
}

void NetworkContext::start( const std::shared_ptr< Transfer >& transfer ) noexcept
{
	transfer->easy.reset( curl_easy_init() );
	if ( !transfer->easy )
	{
		finish( transfer, CURLE_OUT_OF_MEMORY );
		return;
	}

	const auto result { configure( *transfer ) };
	if ( result != CURLE_OK )
	{
		finish( transfer, result );
		return;
	}

	auto* easy { transfer->easy.get() };
	try
	{
		m_active.emplace( easy, transfer );
	}
	catch ( ... )
	{
		finish( transfer, CURLE_OUT_OF_MEMORY );
		return;
	}

	if ( curl_multi_add_handle( m_multi, easy ) != CURLM_OK )
	{
		m_active.erase( easy );
		finish( transfer, CURLE_FAILED_INIT );
	}
}

void NetworkContext::finish( const std::shared_ptr< Transfer >& transfer, CURLcode result )
{
	transfer->easy.reset();
	transfer->response.body->finish( result == CURLE_OK ? std::string_view {} : curl_easy_strerror( result ) );
	if ( !transfer->headers_sent )
	{
		transfer->header_result = result == CURLE_OK ? CURLE_WEIRD_SERVER_REPLY : result;
		transfer->headers_ready.post();
	}
}

void NetworkContext::remove( const std::shared_ptr< Transfer >& transfer, CURLcode result )
{
	auto* easy { transfer->easy.get() };
	curl_multi_remove_handle( m_multi, easy );
	m_active.erase( easy );
	finish( transfer, result );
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

	for ( const auto& [ hostname, domain ] : m_domains )
	{
		for ( const auto& transfer : domain->waiting ) finish( transfer, result );
	}

	m_domains.clear();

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

void NetworkContext::shutdown()
{
	loop()->runImmediatelyOrRunInEventBaseThreadAndWait( [ this ] { close( CURLE_ABORTED_BY_CALLBACK ); } );
}

folly::coro::Task< std::expected< NetworkContext::Response, std::string > > NetworkContext::get( std::string url )
{
	return request( Request { .url = std::move( url ) } );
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

	const auto transfer { std::make_shared< Transfer >( std::string { parsed.get_href() }, std::string { hostname } ) };
	for ( const auto& [ name, value ] : request.headers )
	{
		auto* headers {
			curl_slist_append( transfer->headers.get(), ( name + ( value.empty() ? ";" : ": " + value ) ).c_str() )
		};
		if ( !headers ) co_return std::unexpected { std::string { "Cannot allocate request headers" } };

		if ( headers != transfer->headers.get() ) transfer->headers.reset( headers );
	}

	const auto context { shared_from_this() };
	const std::weak_ptr< NetworkContext > weak_context { context };
	const std::weak_ptr< Transfer > weak_transfer { transfer };

	transfer->response.body->resume = [ weak_context, weak_transfer ]
	{
		const auto owner { weak_context.lock() };
		const auto active { weak_transfer.lock() };
		if ( !owner || !active ) return;

		owner->loop()->runInEventBaseThreadAlwaysEnqueue(
			[ self = owner.get(), active ]
			{
				if ( !active->easy ) return;

				const auto result { curl_easy_pause( active->easy.get(), CURLPAUSE_CONT ) };
				if ( result != CURLE_OK ) self->remove( active, result );
			} );
	};

	transfer->response.body->abort = [ weak_context, weak_transfer ]
	{
		const auto owner { weak_context.lock() };
		const auto active { weak_transfer.lock() };
		if ( !owner || !active ) return;

		owner->loop()->runInEventBaseThreadAlwaysEnqueue( [ self = owner.get(), active ] { self->cancel( active ); } );
	};

	loop()->runInEventBaseThreadAlwaysEnqueue( [ this, transfer ] { enqueue( transfer ); } );
	const folly::CancellationCallback cancellation { token, [ body = transfer->response.body ] { body->cancel(); } };
	co_await transfer->headers_ready;

	if ( token.isCancellationRequested() ) throw folly::OperationCancelled {};

	if ( transfer->header_result != CURLE_OK )
		co_return std::unexpected { std::string { curl_easy_strerror( transfer->header_result ) } };

	auto& response { transfer->response };
	co_return Response {
		.status = response.status,
		.status_text = std::move( response.status_text ),
		.url = std::move( response.url ),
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
