#include "OAuthCodeFlow.hpp"

#include <folly/base64.h>

#include <algorithm>
#include <array>
#include <span>
#include <stdexcept>

#include "HttpUrl.hpp"
#include "bindings/crypto/CryptoOperations.hpp"
#include "idhan/SHA256.hpp"

namespace idhan::downloader
{

std::string randomOAuthValue()
{
	std::array< std::byte, 32 > bytes {};
	if ( !js::crypto::fillRandom( bytes ) ) throw std::runtime_error { "Could not generate OAuth randomness" };
	return folly::base64URLEncode( { reinterpret_cast< const char* >( bytes.data() ), bytes.size() } );
}

std::string oauthCodeChallenge( const std::string_view verifier )
{
	const auto digest { SHA256::hash( std::as_bytes( std::span { verifier } ) ) };
	return folly::base64URLEncode( { reinterpret_cast< const char* >( digest.data().data() ), digest.data().size() } );
}

bool isVisibleAscii( const std::string_view text )
{
	return std::ranges::all_of( text, []( const unsigned char c ) { return c >= 0x21 && c <= 0x7e; } );
}

bool isOAuthHttpsUrl( const ada::url_aggregator& url )
{
	return url.get_protocol() == "https:" && url.get_username().empty() && url.get_password().empty()
	    && url.get_hash().empty();
}

ada::url_aggregator oauthHttpsUrl( const std::string_view text )
{
	auto url { parseHttpUrl( text ) };
	if ( !isOAuthHttpsUrl( url ) )
		throw std::runtime_error { "OAuth URLs must use HTTPS without user information or fragments" };
	return url;
}

std::optional< std::string > oauthCallbackCode(
	const std::string_view callback,
	const std::string_view redirect_uri,
	const std::string_view state )
try
{
	const auto url { parseHttpUrl( callback ) };
	const auto expected { parseHttpUrl( redirect_uri ) };
	if ( !isOAuthHttpsUrl( url ) || url.get_origin() != expected.get_origin()
	     || url.get_pathname() != expected.get_pathname() )
		return std::nullopt;


	ada::url_search_params params { url.get_search() };
	if ( params.has( "error" ) ) return std::nullopt;


	if ( !state.empty() )
	{
		const auto states { params.get_all( "state" ) };
		if ( states.size() != 1 || states.front() != state ) return std::nullopt;
	}


	const auto codes { params.get_all( "code" ) };
	if ( codes.size() != 1 || codes.front().empty() || !isVisibleAscii( codes.front() ) ) return std::nullopt;


	return std::string { codes.front() };
}
catch ( const std::invalid_argument& )
{
	return std::nullopt;
}

} // namespace idhan::downloader
