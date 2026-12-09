#pragma once

#include <optional>
#include <string_view>

namespace idhan::js::crypto
{

enum class CryptoAlgorithm
{
	aes_ctr,
	aes_cbc,
	aes_gcm,
	hmac,
	pbkdf2,
	sha1,
	sha256,
	sha384,
	sha512,
};

[[nodiscard]] std::string_view algorithmName( CryptoAlgorithm algorithm );
[[nodiscard]] std::optional< CryptoAlgorithm > findAlgorithm( std::string_view name );
[[nodiscard]] bool isDigest( CryptoAlgorithm algorithm );
[[nodiscard]] bool isAes( CryptoAlgorithm algorithm );

} // namespace idhan::js::crypto
