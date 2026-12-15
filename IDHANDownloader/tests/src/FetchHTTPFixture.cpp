#include "FetchHTTPFixture.hpp"

#include <folly/Range.h>

#include <arpa/inet.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cstdlib>
#include <format>
#include <optional>
#include <string_view>
#include <system_error>
#include <utility>

namespace idhan::js::tests
{

using namespace std::chrono_literals;

static void checkSocket( const int result, const char* operation )
{
	if ( result < 0 ) throw std::system_error( errno, std::generic_category(), operation );
}

FetchHTTPFixture::FetchHTTPFixture( std::string_view benchmark_data ) : m_benchmark_data( benchmark_data )
{
	const int fd { socket( AF_INET, SOCK_STREAM, 0 ) };
	checkSocket( fd, "Creating fetch fixture listener" );
	m_listener = folly::File { fd, true };
	checkSocket( fcntl( fd, F_SETFL, O_NONBLOCK ), "Making fetch fixture listener nonblocking" );

	sockaddr_in address {};
	address.sin_family = AF_INET;
	address.sin_addr.s_addr = htonl( INADDR_LOOPBACK );
	auto* socket_address { reinterpret_cast< sockaddr* >( &address ) };
	checkSocket( bind( fd, socket_address, sizeof( address ) ), "Binding fetch fixture listener" );
	checkSocket( listen( fd, 16 ), "Listening on fetch fixture socket" );
	socklen_t size { sizeof( address ) };
	checkSocket( getsockname( fd, socket_address, &size ), "Reading fetch fixture port" );
	m_port = ntohs( address.sin_port );

	const auto* no_proxy { std::getenv( "no_proxy" ) };
	if ( no_proxy ) m_old_no_proxy = no_proxy;

	m_acceptor = std::jthread { [ this ]( const std::stop_token stop ) { acceptConnections( stop ); } };
	checkSocket( setenv( "no_proxy", "127.0.0.1", 1 ), "Bypassing proxies for fetch fixture" );
}

FetchHTTPFixture::~FetchHTTPFixture()
{
	m_acceptor.request_stop();
	m_acceptor.join();
	m_connections.clear();

	if ( m_old_no_proxy ) setenv( "no_proxy", m_old_no_proxy->c_str(), 1 );
	else unsetenv( "no_proxy" );
}

std::string FetchHTTPFixture::origin() const
{
	return std::format( "http://127.0.0.1:{}", m_port );
}

network::HostLanes FetchHTTPFixture::loopbackLanes( const network::HostLanePolicy policy )
{
	network::HostLanes lanes {};
	lanes.add( "127.0.0.1", false, policy );
	return lanes;
}

void FetchHTTPFixture::acceptConnections( const std::stop_token stop )
{
	pollfd listener { m_listener.fd(), POLLIN, 0 };
	while ( !stop.stop_requested() )
	{
		if ( poll( &listener, 1, 50 ) <= 0 ) continue;

		const int fd { accept( m_listener.fd(), nullptr, nullptr ) };
		if ( fd < 0 ) continue;

		folly::File connection { fd, true };
		m_connections.emplace_back(
			[ this, socket = std::move( connection ) ]( const std::stop_token token ) { serve( token, socket.fd() ); } );
	}
}

static bool sendBytes( const int socket, std::string_view bytes )
{
	while ( !bytes.empty() )
	{
		const auto sent { send( socket, bytes.data(), bytes.size(), MSG_NOSIGNAL ) };
		if ( sent < 0 && errno == EINTR ) continue;

		if ( sent <= 0 ) return false;

		bytes.remove_prefix( static_cast< std::size_t >( sent ) );
	}
	return true;
}

static void sendTooManyRequests( const int socket, const std::string_view header )
{
	sendBytes(
		socket,
		std::format( "HTTP/1.1 429 Too Many Requests\r\n{}Content-Length: 0\r\nConnection: close\r\n\r\n", header ) );
}

static void sendBody( const int socket, const std::string_view body )
{
	if ( sendBytes( socket, std::format( "HTTP/1.1 200 OK\r\nContent-Length: {}\r\nConnection: close\r\n\r\n", body.size() ) ) )
		sendBytes( socket, body );
}

static std::optional< std::string_view > headerValue( const std::string_view head, const std::string_view name )
{
	for ( auto line_start { head.find( "\r\n" ) }; line_start != std::string_view::npos; )
	{
		line_start += 2;
		const auto line_end { head.find( "\r\n", line_start ) };
		const auto line { head.substr( line_start, line_end - line_start ) };
		line_start = line_end;
		const auto separator { line.find( ':' ) };
		if ( separator == std::string_view::npos ) continue;

		if ( !std::ranges::equal( line.substr( 0, separator ), name, folly::AsciiCaseInsensitive {} ) ) continue;

		const auto value { line.substr( separator + 1 ) };
		return value.substr( std::min( value.find_first_not_of( ' ' ), value.size() ) );
	}

	return std::nullopt;
}

static void echoRequest( const int socket, const std::string_view method, std::string request )
{
	const auto head_end { request.find( "\r\n\r\n" ) + 4 };
	const auto head { std::string { request.substr( 0, head_end ) } };
	const auto length_text { headerValue( head, "Content-Length" ).value_or( "0" ) };
	std::size_t length {};
	const auto parsed { std::from_chars( length_text.data(), length_text.data() + length_text.size(), length ) };
	if ( parsed.ec != std::errc {} ) return;

	while ( request.size() - head_end < length )
	{
		char buffer[ 1024 ];
		const auto count { recv( socket, buffer, sizeof( buffer ), 0 ) };
		if ( count <= 0 ) return;

		request.append( buffer, static_cast< std::size_t >( count ) );
	}

	sendBody(
		socket,
		std::format(
			"{}\n{}\n{}\n{}",
			method,
			headerValue( head, "Content-Type" ).value_or( "-" ),
			headerValue( head, "X-Test" ).value_or( "-" ),
			std::string_view { request }.substr( head_end, length ) ) );
}

void FetchHTTPFixture::serve( const std::stop_token stop, const int socket )
{
	const timeval timeout { 2, 0 };
	if ( setsockopt( socket, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof( timeout ) ) < 0 ) return;

	if ( setsockopt( socket, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof( timeout ) ) < 0 ) return;

	std::string request {};
	while ( !request.contains( "\r\n\r\n" ) )
	{
		char buffer[ 1024 ];
		const auto count { recv( socket, buffer, sizeof( buffer ), 0 ) };
		if ( count <= 0 ) return;

		request.append( buffer, static_cast< std::size_t >( count ) );
		if ( request.size() > 8192 ) return;
	}

	const auto method_end { request.find( ' ' ) };
	if ( method_end == std::string::npos ) return;

	const auto target_end { request.find( ' ', method_end + 1 ) };
	if ( target_end == std::string::npos ) return;

	const auto method { std::string_view { request }.substr( 0, method_end ) };
	const auto path { std::string_view { request }.substr( method_end + 1, target_end - method_end - 1 ) };
	if ( path == "/echo" )
	{
		echoRequest( socket, method, std::move( request ) );
		return;
	}

	if ( path == "/user-agent" )
	{
		sendBody( socket, headerValue( request, "User-Agent" ).value_or( "-" ) );
		return;
	}

	if ( path == "/missing" || path == "/missing-once" )
	{
		const int attempt { ++m_rate_limit_hits };
		if ( path == "/missing-once" && attempt > 1 )
			sendBody( socket, "available" );
		else
		{
			const auto body { std::to_string( attempt ) };
			sendBytes(
				socket,
				std::format(
					"HTTP/1.1 404 Not Found\r\nContent-Length: {}\r\nConnection: close\r\n\r\n{}",
					body.size(),
					body ) );
		}
		return;
	}

	if ( method != "GET" ) return;

	if ( path == "/release" )
	{
		{
			const std::lock_guard lock { m_gate_mutex };
			m_released = true;
		}
		m_gate.notify_all();
		sendBytes( socket, "HTTP/1.1 204 No Content\r\nConnection: close\r\n\r\n" );
		return;
	}

	if ( path == "/gated" )
	{
		if ( !sendBytes( socket, "HTTP/1.1 200 OK\r\nContent-Length: 4\r\nX-Stream-Test: yes\r\nConnection: close\r\n\r\n" ) ) return;

		std::unique_lock lock { m_gate_mutex };
		const auto released {
			m_gate.wait_for( lock, stop, std::chrono::seconds { 7 }, [ this ] { return m_released; } )
		};
		if ( released ) sendBytes( socket, "live" );

		return;
	}

	if ( path == "/large-buffered" )
	{
		const std::string chunk( 64 * 1024, 'x' );
		const std::size_t repeats { 1024 };
		const auto length { chunk.size() * repeats + 1 };
		if ( !sendBytes(
				 socket, std::format( "HTTP/1.1 200 OK\r\nContent-Length: {}\r\nConnection: close\r\n\r\n", length ) ) )
			return;

		for ( std::size_t index {}; index < repeats; ++index )
		{
			if ( !sendBytes( socket, chunk ) ) return;
		}

		if ( sendBytes( socket, "y" ) )
		{
			const std::lock_guard lock { m_gate_mutex };
			m_large_buffered_sent = true;
		}
		m_gate.notify_all();
		return;
	}

	if ( path == "/large-buffered-status" )
	{
		std::unique_lock lock { m_gate_mutex };
		const bool sent {
			m_gate.wait_for( lock, stop, std::chrono::seconds { 10 }, [ this ] { return m_large_buffered_sent; } )
		};
		lock.unlock();
		sendBody( socket, sent ? "sent" : "blocked" );
		return;
	}

	if ( path.starts_with( "/throughput/" ) )
	{
		const auto requested { path.substr( std::string_view { "/throughput/" }.size() ) };
		std::size_t length {};
		const auto parsed { std::from_chars( requested.data(), requested.data() + requested.size(), length ) };
		const auto valid_length { parsed.ec == std::errc {} && parsed.ptr == requested.data() + requested.size()
			                       && length > 0 && length <= m_benchmark_data.size() };
		if ( valid_length ) sendBody( socket, m_benchmark_data.substr( 0, length ) );
		else sendBytes( socket, "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n" );

		return;
	}

	const bool limited { path == "/limited" && m_rate_limit_hits++ < 2 };
	if ( limited )
	{
		sendTooManyRequests( socket, {} );
		return;
	}

	const bool retry_after { path == "/retry-after" && m_rate_limit_hits++ < 1 };
	if ( retry_after )
	{
		sendTooManyRequests( socket, "Retry-After: 2\r\n" );
		return;
	}

	const bool retry_date { path == "/retry-date" && m_rate_limit_hits++ < 1 };
	if ( retry_date )
	{
		const auto retry_at { std::chrono::floor< std::chrono::seconds >( std::chrono::system_clock::now() + 3s ) };
		sendTooManyRequests( socket, std::format( "Retry-After: {:%a, %d %b %Y %H:%M:%S} GMT\r\n", retry_at ) );
		return;
	}

	if ( path == "/dated" )
	{
		const std::string_view body { "dated" };
		const auto head { std::format(
			"HTTP/1.1 200 OK\r\nLast-Modified: Wed, 21 Oct 2015 07:28:00 GMT\r\nContent-Length: {}\r\n"
			"Connection: close\r\n\r\n",
			body.size() ) };
		if ( sendBytes( socket, head ) ) sendBytes( socket, body );

		return;
	}

	if ( path == "/truncated" )
	{
		sendBytes( socket, "HTTP/1.1 200 OK\r\nContent-Length: 4\r\nConnection: close\r\n\r\nx" );
		return;
	}

	std::string body {};
	const bool small { path == "/small" || path == "/limited" || path == "/retry-after" || path == "/retry-date" };
	if ( small )
		body = "small response";
	else if ( path == "/json" ) body = R"({"ok":true})";
	else if ( path == "/boundary" ) body.assign( IDHAN_DOWNLOAD_BUFFER_BYTES, 'x' );
	else if ( path == "/large" )
	{
		body.resize( IDHAN_DOWNLOAD_BUFFER_BYTES + 150'000 );
		for ( std::size_t index {}; index < body.size(); ++index )
			body[ index ] = static_cast< char >( ( index * 31 ^ ( index >> 8 ) ^ ( index >> 16 ) ) & 255 );
	}
	else
	{
		sendBytes( socket, "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n" );
		return;
	}

	sendBody( socket, body );
}

} // namespace idhan::js::tests
