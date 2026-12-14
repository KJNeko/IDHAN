#pragma once
#include <folly/io/IOBuf.h>
#include <folly/io/IOBufQueue.h>

#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace idhan::http
{

enum class WebSocketOpcode : std::uint8_t
{
	continuation = 0x0,
	text = 0x1,
	binary = 0x2,
	close = 0x8,
	ping = 0x9,
	pong = 0xA
};

enum class WebSocketCloseCode : std::uint16_t
{
	normal = 1000,
	going_away = 1001,
	protocol_error = 1002,
	unsupported_data = 1003,
	no_status = 1005,
	invalid_payload = 1007,
	policy_violation = 1008,
	message_too_big = 1009,
	internal_error = 1011
};

struct WebSocketFrame
{
	WebSocketOpcode opcode;
	bool fin;
	std::string payload;
};

struct WebSocketFrameError
{
	WebSocketCloseCode code;
	std::string reason;
};

struct WebSocketClose
{
	WebSocketCloseCode code;
	std::string reason;
};

[[nodiscard]] std::expected< std::optional< WebSocketFrame >, WebSocketFrameError > parseClientFrame(
	folly::IOBufQueue& input,
	std::size_t max_payload );

[[nodiscard]] std::unique_ptr< folly::IOBuf > serializeServerFrame( WebSocketOpcode opcode, std::string_view payload );

[[nodiscard]] std::unique_ptr< folly::IOBuf > serializeCloseFrame( WebSocketCloseCode code, std::string_view reason );

[[nodiscard]] std::expected< WebSocketClose, WebSocketFrameError > parseClosePayload( std::string_view payload );

} // namespace idhan::http
