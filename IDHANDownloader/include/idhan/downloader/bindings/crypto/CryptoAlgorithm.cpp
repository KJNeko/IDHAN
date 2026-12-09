#include "CryptoAlgorithm.hpp"

#include <algorithm>
#include <array>
#include <utility>

#include "idhan/downloader/bindings/fetch/HttpSyntax.hpp"

namespace idhan::js::crypto
{

static constexpr std::array< std::pair< CryptoAlgorithm, std::string_view >, 9 > algorithm_names { {
	{ CryptoAlgorithm::aes_ctr, "AES-CTR" },
	{ CryptoAlgorithm::aes_cbc, "AES-CBC" },
	{ CryptoAlgorithm::aes_gcm, "AES-GCM" },
	{ CryptoAlgorithm::hmac, "HMAC" },
	{ CryptoAlgorithm::pbkdf2, "PBKDF2" },
	{ CryptoAlgorithm::sha1, "SHA-1" },
	{ CryptoAlgorithm::sha256, "SHA-256" },
	{ CryptoAlgorithm::sha384, "SHA-384" },
	{ CryptoAlgorithm::sha512, "SHA-512" },
} };
static constexpr std::array< CryptoAlgorithm, 4 > digest_algorithms {
	{ CryptoAlgorithm::sha1, CryptoAlgorithm::sha256, CryptoAlgorithm::sha384, CryptoAlgorithm::sha512 }
};
static constexpr std::array< CryptoAlgorithm, 3 > aes_algorithms {
	{ CryptoAlgorithm::aes_ctr, CryptoAlgorithm::aes_cbc, CryptoAlgorithm::aes_gcm }
};

std::string_view algorithmName( const CryptoAlgorithm algorithm )
{
	const auto found {
		std::ranges::find( algorithm_names, algorithm, &std::pair< CryptoAlgorithm, std::string_view >::first )
	};
	return found->second;
}

std::optional< CryptoAlgorithm > findAlgorithm( const std::string_view name )
{
	const auto found { std::ranges::find_if(
		algorithm_names, [ name ]( const auto& entry ) { return network::equalsIgnoreCase( entry.second, name ); } ) };
	if ( found == algorithm_names.end() ) return std::nullopt;

	return found->first;
}

bool isDigest( const CryptoAlgorithm algorithm )
{
	return std::ranges::contains( digest_algorithms, algorithm );
}

bool isAes( const CryptoAlgorithm algorithm )
{
	return std::ranges::contains( aes_algorithms, algorithm );
}

} // namespace idhan::js::crypto
