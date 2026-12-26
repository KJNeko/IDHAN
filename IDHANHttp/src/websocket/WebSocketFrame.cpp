#include "idhan/http/websocket/WebSocketFrame.hpp"

#include <folly/io/Cursor.h>

#include <array>
#include <simdjson.h>

namespace idhan::http
{

static constexpr std::uint8_t fin_bit { 0x80 };
static constexpr std::uint8_t reserved_bits { 0x70 };
static constexpr std::uint8_t opcode_bits { 0x0F };
static constexpr std::uint8_t mask_bit { 0x80 };
static constexpr std::uint8_t length_bits { 0x7F };
static constexpr std::uint8_t control_bit { 0x08 };
static constexpr std::size_t max_control_payload { 125 };
static constexpr std::uint8_t length_16_marker { 126 };
static constexpr std::uint8_t length_64_marker { 127 };

static bool isKnownOpcode( const std::uint8_t opcode )
{
	switch ( static_cast< WebSocketOpcode >( opcode ) )
	{
		case WebSocketOpcode::continuation:
		case WebSocketOpcode::text:
		case WebSocketOpcode::binary:
		case WebSocketOpcode::close:
		case WebSocketOpcode::ping:
		case WebSocketOpcode::pong:
			return true;
	}
	return false;
}

static bool isValidReceivedCloseCode( const std::uint16_t code )
{
	const bool defined_by_protocol { ( code >= 1000 && code <= 1003 ) || ( code >= 1007 && code <= 1011 ) };
	const bool registered_or_private { code >= 3000 && code <= 4999 };
	return defined_by_protocol || registered_or_private;
}

static WebSocketFrameError protocolError( std::string reason )
{
	return WebSocketFrameError { WebSocketCloseCode::protocol_error, std::move( reason ) };
}

std::expected< std::optional< WebSocketFrame >, WebSocketFrameError > parseClientFrame(
	folly::IOBufQueue& input,
	const std::size_t max_payload )
{
	if ( input.empty() ) return std::nullopt;

	folly::io::Cursor cursor { input.front() };
	if ( !cursor.canAdvance( 2 ) ) return std::nullopt;

	const auto first { cursor.read< std::uint8_t >() };
	const auto second { cursor.read< std::uint8_t >() };

	const bool fin { ( first & fin_bit ) != 0 };
	const std::uint8_t opcode { static_cast< std::uint8_t >( first & opcode_bits ) };
	const bool control { ( opcode & control_bit ) != 0 };
	const bool masked { ( second & mask_bit ) != 0 };
	const std::uint8_t short_length { static_cast< std::uint8_t >( second & length_bits ) };

	if ( ( first & reserved_bits ) != 0 ) return std::unexpected( protocolError( "Reserved bits must be zero" ) );
	if ( !isKnownOpcode( opcode ) ) return std::unexpected( protocolError( "Unknown opcode" ) );
	if ( !masked ) return std::unexpected( protocolError( "Client frames must be masked" ) );
	if ( control && ( !fin || short_length > max_control_payload ) )
		return std::unexpected( protocolError( "Control frames must be final and at most 125 bytes" ) );

	std::size_t header_size { 2 };
	std::uint64_t length { short_length };
	if ( short_length == length_16_marker )
	{
		if ( !cursor.canAdvance( 2 ) ) return std::nullopt;

		length = cursor.readBE< std::uint16_t >();
		header_size += 2;
	}
	else if ( short_length == length_64_marker )
	{
		if ( !cursor.canAdvance( 8 ) ) return std::nullopt;

		length = cursor.readBE< std::uint64_t >();
		header_size += 8;
		if ( ( length >> 63 ) != 0 ) return std::unexpected( protocolError( "Payload length is out of range" ) );
	}

	if ( length > max_payload )
		return std::unexpected( WebSocketFrameError { WebSocketCloseCode::message_too_big, "Message is too large" } );

	std::array< std::uint8_t, 4 > mask {};
	if ( !cursor.canAdvance( mask.size() + length ) ) return std::nullopt;

	cursor.pull( mask.data(), mask.size() );
	header_size += mask.size();

	std::string payload( length, '\0' );
	cursor.pull( payload.data(), payload.size() );
	for ( std::size_t index {}; index < payload.size(); ++index )
		payload[ index ] = static_cast< char >( payload[ index ] ^ mask[ index % mask.size() ] );

	input.trimStart( header_size + payload.size() );
	return WebSocketFrame { static_cast< WebSocketOpcode >( opcode ), fin, std::move( payload ) };
}

std::unique_ptr< folly::IOBuf > serializeServerFrame( const WebSocketOpcode opcode, const std::string_view payload )
{
	const auto length { payload.size() };
	const bool needs_16_bit_length { length > max_control_payload };
	const bool needs_64_bit_length { length > 0xFFFF };

	folly::IOBufQueue output {};
	folly::io::QueueAppender appender { &output, 10 + length };
	appender.write< std::uint8_t >( static_cast< std::uint8_t >( fin_bit | static_cast< std::uint8_t >( opcode ) ) );

	if ( needs_64_bit_length )
	{
		appender.write< std::uint8_t >( length_64_marker );
		appender.writeBE< std::uint64_t >( length );
	}
	else if ( needs_16_bit_length )
	{
		appender.write< std::uint8_t >( length_16_marker );
		appender.writeBE< std::uint16_t >( static_cast< std::uint16_t >( length ) );
	}
	else
		appender.write< std::uint8_t >( static_cast< std::uint8_t >( length ) );

	appender.push( reinterpret_cast< const std::uint8_t* >( payload.data() ), length );
	return output.move();
}

std::unique_ptr< folly::IOBuf > serializeCloseFrame( const WebSocketCloseCode code, const std::string_view reason )
{
	if ( code == WebSocketCloseCode::no_status ) return serializeServerFrame( WebSocketOpcode::close, {} );

	const auto code_value { static_cast< std::uint16_t >( code ) };
	std::string payload {};
	payload.push_back( static_cast< char >( code_value >> 8 ) );
	payload.push_back( static_cast< char >( code_value & 0xFF ) );
	payload.append( reason.substr( 0, max_control_payload - 2 ) );
	return serializeServerFrame( WebSocketOpcode::close, payload );
}

std::expected< WebSocketClose, WebSocketFrameError > parseClosePayload( const std::string_view payload )
{
	if ( payload.empty() ) return WebSocketClose { WebSocketCloseCode::no_status, {} };
	if ( payload.size() == 1 ) return std::unexpected( protocolError( "Close payload is truncated" ) );

	const auto high { static_cast< std::uint8_t >( payload[ 0 ] ) };
	const auto low { static_cast< std::uint8_t >( payload[ 1 ] ) };
	const auto code { static_cast< std::uint16_t >( ( high << 8 ) | low ) };
	if ( !isValidReceivedCloseCode( code ) ) return std::unexpected( protocolError( "Invalid close code" ) );

	const auto reason { payload.substr( 2 ) };
	if ( !simdjson::validate_utf8( reason.data(), reason.size() ) )
		return std::unexpected(
			WebSocketFrameError { WebSocketCloseCode::invalid_payload, "Close reason is not valid UTF-8" } );

	return WebSocketClose { static_cast< WebSocketCloseCode >( code ), std::string { reason } };
}

} // namespace idhan::http
