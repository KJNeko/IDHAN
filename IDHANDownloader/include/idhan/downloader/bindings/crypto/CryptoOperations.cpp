#include "CryptoOperations.hpp"

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>

#include <algorithm>
#include <array>
#include <climits>
#include <format>
#include <memory>
#include <optional>
#include <ranges>
#include <string_view>
#include <utility>

namespace idhan::js::crypto
{

struct CipherDeleter
{
	void operator()( EVP_CIPHER* cipher ) const noexcept { EVP_CIPHER_free( cipher ); }
};

struct CipherContextDeleter
{
	void operator()( EVP_CIPHER_CTX* context ) const noexcept { EVP_CIPHER_CTX_free( context ); }
};

struct DigestDeleter
{
	void operator()( EVP_MD* digest ) const noexcept { EVP_MD_free( digest ); }
};

using Cipher = std::unique_ptr< EVP_CIPHER, CipherDeleter >;
using CipherContext = std::unique_ptr< EVP_CIPHER_CTX, CipherContextDeleter >;

static constexpr std::size_t max_update_bytes { 1 << 30 };
static constexpr std::size_t aes_block_bytes { 16 };

static std::unexpected< OperationError > failure( std::string message )
{
	return std::unexpected { OperationError { std::move( message ) } };
}

static const unsigned char* bytesOf( const std::span< const std::byte > bytes )
{
	return reinterpret_cast< const unsigned char* >( bytes.data() );
}

static const char* digestName( const CryptoAlgorithm hash )
{
	switch ( hash )
	{
		case CryptoAlgorithm::sha1:
			return "SHA1";
		case CryptoAlgorithm::sha256:
			return "SHA256";
		case CryptoAlgorithm::sha384:
			return "SHA384";
		case CryptoAlgorithm::sha512:
			return "SHA512";
		case CryptoAlgorithm::aes_ctr:
		case CryptoAlgorithm::aes_cbc:
		case CryptoAlgorithm::aes_gcm:
		case CryptoAlgorithm::hmac:
		case CryptoAlgorithm::pbkdf2:
			return nullptr;
	}

	return nullptr;
}

static std::expected< Cipher, OperationError > fetchCipher( const std::string_view mode, const std::size_t key_bytes )
{
	const auto name { std::format( "AES-{}-{}", key_bytes * 8, mode ) };
	Cipher cipher { EVP_CIPHER_fetch( nullptr, name.c_str(), nullptr ) };
	if ( !cipher ) return failure( std::format( "{} is unavailable", name ) );

	return cipher;
}

static bool updateCipher(
	EVP_CIPHER_CTX& context,
	const std::span< const std::byte > input,
	std::byte* output,
	std::size_t& produced )
{
	for ( std::size_t offset {}; offset < input.size(); )
	{
		const auto chunk { std::min( input.size() - offset, max_update_bytes ) };
		auto* target { output ? reinterpret_cast< unsigned char* >( output + produced ) : nullptr };
		int written {};
		const auto updated { EVP_CipherUpdate(
			&context, target, &written, bytesOf( input.subspan( offset ) ), static_cast< int >( chunk ) ) };
		if ( updated != 1 ) return false;

		produced += static_cast< std::size_t >( written );
		offset += chunk;
	}

	return true;
}

static std::expected< std::vector< std::byte >, OperationError > transform(
	const EVP_CIPHER& cipher,
	const CipherDirection direction,
	const std::span< const std::byte > key,
	const std::span< const std::byte > iv,
	const std::span< const std::byte > data )
{
	CipherContext context { EVP_CIPHER_CTX_new() };
	if ( !context ) return failure( "Cannot allocate a cipher context" );

	const int encrypting { direction == CipherDirection::encrypt ? 1 : 0 };
	if ( EVP_CipherInit_ex2( context.get(), &cipher, bytesOf( key ), bytesOf( iv ), encrypting, nullptr ) != 1 )
		return failure( "Cannot initialize the cipher" );

	std::vector< std::byte > output( data.size() + aes_block_bytes );
	std::size_t produced {};
	if ( !updateCipher( *context, data, output.data(), produced ) ) return failure( "The cipher rejected the data" );

	int finished {};
	auto* tail { reinterpret_cast< unsigned char* >( output.data() + produced ) };
	if ( EVP_CipherFinal_ex( context.get(), tail, &finished ) != 1 )
		return failure( direction == CipherDirection::decrypt ? "Decryption failed" : "Encryption failed" );

	output.resize( produced + static_cast< std::size_t >( finished ) );
	return output;
}

std::expected< std::vector< std::byte >, OperationError > digest(
	const CryptoAlgorithm hash,
	const std::span< const std::byte > data )
{
	std::vector< std::byte > output( EVP_MAX_MD_SIZE );
	std::size_t length {};
	auto* target { reinterpret_cast< unsigned char* >( output.data() ) };
	if ( EVP_Q_digest( nullptr, digestName( hash ), nullptr, data.data(), data.size(), target, &length ) != 1 )
		return failure( "Digest failed" );

	output.resize( length );
	return output;
}

std::expected< std::vector< std::byte >, OperationError > aesCbc(
	const CipherDirection direction,
	const std::span< const std::byte > key,
	const std::span< const std::byte > iv,
	const std::span< const std::byte > data )
{
	return fetchCipher( "CBC", key.size() )
	    .and_then( [ & ]( const Cipher& cipher ) { return transform( *cipher, direction, key, iv, data ); } );
}

static std::uint64_t readBigEndian( const std::span< const std::byte > bytes )
{
	std::uint64_t value {};
	for ( const auto byte : bytes ) value = ( value << 8 ) | std::to_integer< std::uint64_t >( byte );

	return value;
}

static void writeBigEndian( const std::span< std::byte > bytes, std::uint64_t value )
{
	for ( auto& byte : bytes | std::views::reverse )
	{
		byte = static_cast< std::byte >( value & 0xFF );
		value >>= 8;
	}
}

static std::uint64_t lowMask( const std::uint32_t bits )
{
	if ( bits >= 64 ) return ~std::uint64_t {};

	return ( std::uint64_t { 1 } << bits ) - 1;
}

static std::optional< std::uint64_t > blocksBeforeWrap(
	const std::uint64_t high,
	const std::uint64_t low,
	const std::uint32_t length )
{
	if ( length < 64 ) return lowMask( length ) - ( low & lowMask( length ) ) + 1;

	const auto high_mask { lowMask( length - 64 ) };
	if ( ( high & high_mask ) != high_mask ) return std::nullopt;

	if ( low == 0 ) return std::nullopt;

	return ~low + 1;
}

std::expected< std::vector< std::byte >, OperationError > aesCtr(
	const std::span< const std::byte > key,
	const std::span< const std::byte > counter,
	const std::uint32_t length,
	const std::span< const std::byte > data )
{
	auto cipher_e { fetchCipher( "CTR", key.size() ) };
	if ( !cipher_e.has_value() ) return std::unexpected { std::move( cipher_e.error() ) };

	const auto& cipher { *cipher_e };
	const std::uint64_t blocks { ( data.size() + aes_block_bytes - 1 ) / aes_block_bytes };
	const bool exhausts_counter { length < 64 && blocks > lowMask( length ) + 1 };
	if ( exhausts_counter ) return failure( "The data is too long for the counter length" );

	const auto high { readBigEndian( counter.first( 8 ) ) };
	const auto low { readBigEndian( counter.subspan( 8 ) ) };
	const auto wrap { blocksBeforeWrap( high, low, length ) };
	const auto first_blocks { wrap ? std::min( blocks, *wrap ) : blocks };
	const auto first_bytes { std::min< std::size_t >( data.size(), first_blocks * aes_block_bytes ) };
	auto output_e { transform( *cipher, CipherDirection::encrypt, key, counter, data.first( first_bytes ) ) };
	if ( !output_e.has_value() ) return std::unexpected { std::move( output_e.error() ) };

	auto& output { *output_e };
	if ( first_bytes == data.size() ) return std::move( output );

	std::array< std::byte, aes_block_bytes > wrapped {};
	std::ranges::copy( counter, wrapped.begin() );
	const auto field_high { length > 64 ? lowMask( length - 64 ) : 0 };
	writeBigEndian( std::span { wrapped }.first( 8 ), high & ~field_high );
	writeBigEndian( std::span { wrapped }.subspan( 8 ), low & ~lowMask( length ) );
	auto rest_e { transform( *cipher, CipherDirection::encrypt, key, wrapped, data.subspan( first_bytes ) ) };
	if ( !rest_e.has_value() ) return std::unexpected { std::move( rest_e.error() ) };

	output.insert( output.end(), rest_e->begin(), rest_e->end() );
	return std::move( output );
}

std::expected< std::vector< std::byte >, OperationError > aesGcm(
	const CipherDirection direction,
	const std::span< const std::byte > key,
	const std::span< const std::byte > iv,
	const std::span< const std::byte > additional_data,
	const std::size_t tag_bytes,
	const std::span< const std::byte > data )
{
	auto cipher_e { fetchCipher( "GCM", key.size() ) };
	if ( !cipher_e.has_value() ) return std::unexpected { std::move( cipher_e.error() ) };

	CipherContext context { EVP_CIPHER_CTX_new() };
	if ( !context ) return failure( "Cannot allocate a cipher context" );

	const bool decrypting { direction == CipherDirection::decrypt };
	if ( decrypting && data.size() < tag_bytes ) return failure( "The data is shorter than the authentication tag" );

	const int encrypting { decrypting ? 0 : 1 };
	if ( EVP_CipherInit_ex2( context.get(), cipher_e->get(), nullptr, nullptr, encrypting, nullptr ) != 1 )
		return failure( "Cannot initialize the cipher" );

	if ( iv.size() > INT_MAX ) return failure( "The initialization vector is too long" );

	if ( EVP_CIPHER_CTX_ctrl( context.get(), EVP_CTRL_AEAD_SET_IVLEN, static_cast< int >( iv.size() ), nullptr ) != 1 )
		return failure( "The initialization vector length is unsupported" );

	if ( EVP_CipherInit_ex2( context.get(), nullptr, bytesOf( key ), bytesOf( iv ), encrypting, nullptr ) != 1 )
		return failure( "Cannot initialize the cipher" );

	const auto text { decrypting ? data.first( data.size() - tag_bytes ) : data };
	std::vector< std::byte > tag( tag_bytes );
	if ( decrypting )
	{
		std::ranges::copy( data.last( tag_bytes ), tag.begin() );
		const auto tag_set {
			EVP_CIPHER_CTX_ctrl( context.get(), EVP_CTRL_AEAD_SET_TAG, static_cast< int >( tag_bytes ), tag.data() )
		};
		if ( tag_set != 1 ) return failure( "The authentication tag length is unsupported" );
	}

	std::size_t additional_length {};
	if ( !updateCipher( *context, additional_data, nullptr, additional_length ) )
		return failure( "The cipher rejected the additional data" );

	std::vector< std::byte > output( text.size() + tag_bytes );
	std::size_t produced {};
	if ( !updateCipher( *context, text, output.data(), produced ) ) return failure( "The cipher rejected the data" );

	int finished {};
	auto* tail { reinterpret_cast< unsigned char* >( output.data() + produced ) };
	if ( EVP_CipherFinal_ex( context.get(), tail, &finished ) != 1 )
		return failure( decrypting ? "Authentication failed" : "Encryption failed" );

	produced += static_cast< std::size_t >( finished );
	if ( decrypting )
	{
		output.resize( produced );
		return output;
	}

	const auto tag_read {
		EVP_CIPHER_CTX_ctrl( context.get(), EVP_CTRL_AEAD_GET_TAG, static_cast< int >( tag_bytes ), tag.data() )
	};
	if ( tag_read != 1 ) return failure( "Cannot read the authentication tag" );

	output.resize( produced );
	output.insert( output.end(), tag.begin(), tag.end() );
	return output;
}

std::expected< std::vector< std::byte >, OperationError > hmac(
	const CryptoAlgorithm hash,
	const std::span< const std::byte > key,
	const std::span< const std::byte > data )
{
	std::vector< std::byte > output( EVP_MAX_MD_SIZE );
	std::size_t length {};
	auto* target { reinterpret_cast< unsigned char* >( output.data() ) };
	const auto* mac { EVP_Q_mac(
		nullptr,
		"HMAC",
		nullptr,
		digestName( hash ),
		nullptr,
		key.data(),
		key.size(),
		bytesOf( data ),
		data.size(),
		target,
		output.size(),
		&length ) };
	if ( !mac ) return failure( "HMAC failed" );

	output.resize( length );
	return output;
}

std::expected< bool, OperationError > verifyHmac(
	const CryptoAlgorithm hash,
	const std::span< const std::byte > key,
	const std::span< const std::byte > signature,
	const std::span< const std::byte > data )
{
	auto computed_e { hmac( hash, key, data ) };
	if ( !computed_e.has_value() ) return std::unexpected { std::move( computed_e.error() ) };

	const auto& computed { *computed_e };
	if ( computed.size() != signature.size() ) return false;

	return CRYPTO_memcmp( computed.data(), signature.data(), computed.size() ) == 0;
}

std::expected< std::vector< std::byte >, OperationError > pbkdf2(
	const CryptoAlgorithm hash,
	const std::span< const std::byte > password,
	const std::span< const std::byte > salt,
	const std::uint32_t iterations,
	const std::size_t length )
{
	if ( length == 0 ) return std::vector< std::byte > {};

	if ( password.size() > INT_MAX ) return failure( "The password is too long" );

	if ( salt.size() > INT_MAX ) return failure( "The salt is too long" );

	if ( iterations > INT_MAX ) return failure( "The iteration count is too large" );

	if ( length > INT_MAX ) return failure( "The derived length is too large" );

	const std::unique_ptr< EVP_MD, DigestDeleter > digest { EVP_MD_fetch( nullptr, digestName( hash ), nullptr ) };
	if ( !digest ) return failure( "The digest is unavailable" );

	static constexpr unsigned char empty {};
	const auto* password_bytes { password.empty() ? reinterpret_cast< const char* >( &empty ) :
	                                                reinterpret_cast< const char* >( password.data() ) };
	const auto* salt_bytes { salt.empty() ? &empty : bytesOf( salt ) };
	std::vector< std::byte > output( length );
	const auto derived { PKCS5_PBKDF2_HMAC(
		password_bytes,
		static_cast< int >( password.size() ),
		salt_bytes,
		static_cast< int >( salt.size() ),
		static_cast< int >( iterations ),
		digest.get(),
		static_cast< int >( length ),
		reinterpret_cast< unsigned char* >( output.data() ) ) };
	if ( derived != 1 ) return failure( "PBKDF2 failed" );

	return output;
}

bool fillRandom( const std::span< std::byte > bytes )
{
	if ( bytes.empty() ) return true;

	if ( bytes.size() > INT_MAX ) return false;

	return RAND_bytes( reinterpret_cast< unsigned char* >( bytes.data() ), static_cast< int >( bytes.size() ) ) == 1;
}

} // namespace idhan::js::crypto
