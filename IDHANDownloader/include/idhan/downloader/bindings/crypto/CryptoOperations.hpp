#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <vector>

#include "CryptoAlgorithm.hpp"

namespace idhan::js::crypto
{

struct OperationError
{
	std::string message;
};

enum class CipherDirection
{
	encrypt,
	decrypt,
};

[[nodiscard]] std::expected< std::vector< std::byte >, OperationError > digest(
	CryptoAlgorithm hash,
	std::span< const std::byte > data );

[[nodiscard]] std::expected< std::vector< std::byte >, OperationError > aesCbc(
	CipherDirection direction,
	std::span< const std::byte > key,
	std::span< const std::byte > iv,
	std::span< const std::byte > data );

[[nodiscard]] std::expected< std::vector< std::byte >, OperationError > aesCtr(
	std::span< const std::byte > key,
	std::span< const std::byte > counter,
	std::uint32_t length,
	std::span< const std::byte > data );

[[nodiscard]] std::expected< std::vector< std::byte >, OperationError > aesGcm(
	CipherDirection direction,
	std::span< const std::byte > key,
	std::span< const std::byte > iv,
	std::span< const std::byte > additional_data,
	std::size_t tag_bytes,
	std::span< const std::byte > data );

[[nodiscard]] std::expected< std::vector< std::byte >, OperationError > hmac(
	CryptoAlgorithm hash,
	std::span< const std::byte > key,
	std::span< const std::byte > data );

[[nodiscard]] std::expected< bool, OperationError > verifyHmac(
	CryptoAlgorithm hash,
	std::span< const std::byte > key,
	std::span< const std::byte > signature,
	std::span< const std::byte > data );

[[nodiscard]] std::expected< std::vector< std::byte >, OperationError > pbkdf2(
	CryptoAlgorithm hash,
	std::span< const std::byte > password,
	std::span< const std::byte > salt,
	std::uint32_t iterations,
	std::size_t length );

[[nodiscard]] bool fillRandom( std::span< std::byte > bytes );

} // namespace idhan::js::crypto
