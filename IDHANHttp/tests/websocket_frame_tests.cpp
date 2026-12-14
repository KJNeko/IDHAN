#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <string>
#include <string_view>

#include "idhan/http/websocket/WebSocketFrame.hpp"

namespace idhan::http::tests
{

static constexpr std::array< std::uint8_t, 4 > test_mask { { 0x12, 0x34, 0x56, 0x78 } };

static std::string clientFrame(
	const std::uint8_t first_byte,
	const std::string_view payload,
	const bool masked = true )
{
	std::string frame {};
	frame.push_back( static_cast< char >( first_byte ) );

	const std::uint8_t mask_bit { static_cast< std::uint8_t >( masked ? 0x80 : 0x00 ) };
	if ( payload.size() <= 125 )
		frame.push_back( static_cast< char >( mask_bit | payload.size() ) );
	else
	{
		frame.push_back( static_cast< char >( mask_bit | 126 ) );
		frame.push_back( static_cast< char >( payload.size() >> 8 ) );
		frame.push_back( static_cast< char >( payload.size() & 0xFF ) );
	}

	if ( !masked )
	{
		frame.append( payload );
		return frame;
	}

	for ( const auto byte : test_mask ) frame.push_back( static_cast< char >( byte ) );
	for ( std::size_t index {}; index < payload.size(); ++index )
		frame.push_back( static_cast< char >( payload[ index ] ^ test_mask[ index % test_mask.size() ] ) );

	return frame;
}

static folly::IOBufQueue queueOf( const std::string_view bytes )
{
	folly::IOBufQueue queue { folly::IOBufQueue::cacheChainLength() };
	queue.append( bytes.data(), bytes.size() );
	return queue;
}

static std::string bytesOf( const folly::IOBuf& buffer )
{
	return buffer.toString();
}

TEST( WebSocketFrame, ParsesMaskedTextFrame )
{
	auto queue { queueOf( clientFrame( 0x81, "hello" ) ) };
	const auto parsed { parseClientFrame( queue, 1024 ) };

	ASSERT_TRUE( parsed.has_value() );
	ASSERT_TRUE( parsed->has_value() );
	EXPECT_EQ( ( *parsed )->opcode, WebSocketOpcode::text );
	EXPECT_TRUE( ( *parsed )->fin );
	EXPECT_EQ( ( *parsed )->payload, "hello" );
	EXPECT_TRUE( queue.empty() );
}

TEST( WebSocketFrame, ParsesSixteenBitLength )
{
	const std::string payload( 300, 'x' );
	auto queue { queueOf( clientFrame( 0x81, payload ) ) };
	const auto parsed { parseClientFrame( queue, 1024 ) };

	ASSERT_TRUE( parsed.has_value() && parsed->has_value() );
	EXPECT_EQ( ( *parsed )->payload, payload );
}

TEST( WebSocketFrame, WaitsForTheWholeFrame )
{
	const auto frame { clientFrame( 0x81, "hello" ) };
	auto queue { queueOf( std::string_view { frame }.substr( 0, frame.size() - 1 ) ) };

	const auto partial { parseClientFrame( queue, 1024 ) };
	ASSERT_TRUE( partial.has_value() );
	EXPECT_FALSE( partial->has_value() );

	queue.append( frame.data() + frame.size() - 1, 1 );
	const auto complete { parseClientFrame( queue, 1024 ) };
	ASSERT_TRUE( complete.has_value() && complete->has_value() );
	EXPECT_EQ( ( *complete )->payload, "hello" );
}

TEST( WebSocketFrame, LeavesTheNextFrameQueued )
{
	auto queue { queueOf( clientFrame( 0x01, "first" ) + clientFrame( 0x80, "second" ) ) };

	const auto first { parseClientFrame( queue, 1024 ) };
	ASSERT_TRUE( first.has_value() && first->has_value() );
	EXPECT_FALSE( ( *first )->fin );
	EXPECT_EQ( ( *first )->payload, "first" );

	const auto second { parseClientFrame( queue, 1024 ) };
	ASSERT_TRUE( second.has_value() && second->has_value() );
	EXPECT_EQ( ( *second )->opcode, WebSocketOpcode::continuation );
	EXPECT_EQ( ( *second )->payload, "second" );
}

TEST( WebSocketFrame, RejectsUnmaskedClientFrames )
{
	auto queue { queueOf( clientFrame( 0x81, "hello", false ) ) };
	const auto parsed { parseClientFrame( queue, 1024 ) };

	ASSERT_FALSE( parsed.has_value() );
	EXPECT_EQ( parsed.error().code, WebSocketCloseCode::protocol_error );
}

TEST( WebSocketFrame, RejectsReservedBitsAndUnknownOpcodes )
{
	auto reserved { queueOf( clientFrame( 0xC1, "x" ) ) };
	auto unknown { queueOf( clientFrame( 0x83, "x" ) ) };

	EXPECT_FALSE( parseClientFrame( reserved, 1024 ).has_value() );
	EXPECT_FALSE( parseClientFrame( unknown, 1024 ).has_value() );
}

TEST( WebSocketFrame, RejectsFragmentedControlFrames )
{
	auto queue { queueOf( clientFrame( 0x09, "ping" ) ) };
	const auto parsed { parseClientFrame( queue, 1024 ) };

	ASSERT_FALSE( parsed.has_value() );
	EXPECT_EQ( parsed.error().code, WebSocketCloseCode::protocol_error );
}

TEST( WebSocketFrame, RejectsOversizedPayloads )
{
	auto queue { queueOf( clientFrame( 0x81, std::string( 300, 'x' ) ) ) };
	const auto parsed { parseClientFrame( queue, 200 ) };

	ASSERT_FALSE( parsed.has_value() );
	EXPECT_EQ( parsed.error().code, WebSocketCloseCode::message_too_big );
}

TEST( WebSocketFrame, SerializesEachLengthEncoding )
{
	const auto small { bytesOf( *serializeServerFrame( WebSocketOpcode::text, "hi" ) ) };
	EXPECT_EQ( small, std::string( "\x81\x02hi", 4 ) );

	const std::string medium_payload( 300, 'm' );
	const auto medium { bytesOf( *serializeServerFrame( WebSocketOpcode::text, medium_payload ) ) };
	ASSERT_EQ( medium.size(), 4 + medium_payload.size() );
	EXPECT_EQ( medium.substr( 0, 4 ), std::string( "\x81\x7E\x01\x2C", 4 ) );

	const std::string large_payload( 70000, 'l' );
	const auto large { bytesOf( *serializeServerFrame( WebSocketOpcode::binary, large_payload ) ) };
	ASSERT_EQ( large.size(), 10 + large_payload.size() );
	EXPECT_EQ( large.substr( 0, 10 ), std::string( "\x82\x7F\x00\x00\x00\x00\x00\x01\x11\x70", 10 ) );
}

TEST( WebSocketFrame, SerializesCloseFrames )
{
	const auto close { bytesOf( *serializeCloseFrame( WebSocketCloseCode::policy_violation, "no" ) ) };
	EXPECT_EQ( close, std::string( "\x88\x04\x03\xF0no", 6 ) );

	const auto empty { bytesOf( *serializeCloseFrame( WebSocketCloseCode::no_status, "ignored" ) ) };
	EXPECT_EQ( empty, std::string( "\x88\x00", 2 ) );
}

TEST( WebSocketFrame, ParsesClosePayloads )
{
	const auto empty { parseClosePayload( "" ) };
	ASSERT_TRUE( empty.has_value() );
	EXPECT_EQ( empty->code, WebSocketCloseCode::no_status );

	const auto normal { parseClosePayload(
		std::string(
			"\x03\xE8"
			"bye",
			5 ) ) };
	ASSERT_TRUE( normal.has_value() );
	EXPECT_EQ( normal->code, WebSocketCloseCode::normal );
	EXPECT_EQ( normal->reason, "bye" );

	EXPECT_FALSE( parseClosePayload( std::string( "\x03", 1 ) ).has_value() );
	EXPECT_FALSE( parseClosePayload( std::string( "\x03\xED", 2 ) ).has_value() );
	EXPECT_FALSE( parseClosePayload( std::string( "\x03\xE8\xFF", 3 ) ).has_value() );
}

} // namespace idhan::http::tests
