#include "BrowserCookies.hpp"

#include <curl/curl.h>

#include <algorithm>
#include <charconv>
#include <ranges>
#include <utility>

#include "HttpUrl.hpp"
#include "URLHostname.hpp"
#include "bindings/fetch/HttpSyntax.hpp"

namespace idhan::downloader
{

BrowserCookies::BrowserCookies(
	std::string origin,
	std::vector< BrowserCookie > entries,
	std::weak_ptr< BrowserCookieStore > store ) :
  m_entries( std::move( entries ) ),
  m_store( std::move( store ) ),
  origin( std::move( origin ) )
{}

std::string BrowserCookies::header( const std::string_view path, const std::int64_t now ) const
{
	const std::lock_guard lock { m_mutex };
	std::string value;
	for ( const auto& cookie : m_entries )
	{
		if ( cookie.expires && *cookie.expires <= now ) continue;
		if ( !network::isHeaderToken( cookie.name ) || !network::isCookieValue( cookie.value ) ) continue;

		const bool path_prefix { cookie.path.starts_with( '/' ) && path.starts_with( cookie.path ) };
		const bool path_matches {
			path_prefix
			&& ( path.size() == cookie.path.size() || cookie.path.ends_with( '/' )
			     || path[ cookie.path.size() ] == '/' )
		};
		if ( !path_matches ) continue;

		if ( !value.empty() ) value += "; ";
		value += cookie.name + "=" + cookie.value;
	}
	return value;
}

std::vector< BrowserCookieUpdate > BrowserCookies::apply( std::vector< BrowserCookieUpdate > updates )
{
	const std::lock_guard lock { m_mutex };
	std::vector< BrowserCookieUpdate > changed;
	for ( auto& update : updates )
	{
		const auto existing { std::ranges::find_if(
			m_entries,
			[ &update ]( const BrowserCookie& cookie )
			{ return cookie.name == update.name && cookie.domain == update.domain && cookie.path == update.path; } ) };
		const bool found { existing != m_entries.end() };

		if ( !update.value )
		{
			if ( found ) m_entries.erase( existing );
			changed.push_back( std::move( update ) );
			continue;
		}

		const bool unchanged { found && existing->value == *update.value && existing->host_only == update.host_only
			                   && existing->expires == update.expires };
		if ( unchanged ) continue;

		BrowserCookie cookie {
			update.name, *update.value, update.domain, update.path, update.host_only, update.expires
		};
		if ( found )
			*existing = std::move( cookie );
		else
			m_entries.push_back( std::move( cookie ) );

		changed.push_back( std::move( update ) );
	}
	return changed;
}

static std::string defaultCookiePath( const std::string_view request_path )
{
	const auto last_slash { request_path.rfind( '/' ) };
	if ( !request_path.starts_with( '/' ) || last_slash == 0 ) return "/";

	return std::string { request_path.substr( 0, last_slash ) };
}

std::optional< std::string > normalizeCookieDomain( const std::string_view domain )
{
	const bool bracketed_address { domain.starts_with( '[' ) && domain.ends_with( ']' ) };
	const bool malformed_dots {
		domain.empty() || domain.starts_with( '.' ) || domain.ends_with( '.' ) || domain.contains( ".." )
	};
	const bool forbidden_characters {
		domain.find_first_of( "/\\?#@% " ) != std::string_view::npos
		|| std::ranges::any_of( domain, network::isControlCharacter )
	};
	const bool unbracketed_port { domain.contains( ':' ) && !bracketed_address };
	if ( malformed_dots || forbidden_characters || unbracketed_port ) return std::nullopt;

	const auto parsed { tryParseHttpUrl( "https://" + std::string { domain } ) };
	if ( !parsed || parsed->get_hostname().empty() ) return std::nullopt;

	return std::string { normalizeHostname( parsed->get_hostname() ) };
}

static std::optional< std::int64_t > parseMaxAge( const std::string_view text, const std::int64_t now )
{
	const bool numeric { !text.empty() && ( text.front() == '-' || ( text.front() >= '0' && text.front() <= '9' ) ) };
	if ( !numeric ) return std::nullopt;

	std::int64_t seconds {};
	const auto [ end, error ] { std::from_chars( text.data(), text.data() + text.size(), seconds ) };
	if ( error == std::errc::result_out_of_range ) return text.front() == '-' ? now : latest_cookie_expiry;
	if ( error != std::errc {} || end != text.data() + text.size() ) return std::nullopt;

	if ( seconds <= 0 ) return now;

	return seconds >= latest_cookie_expiry - now ? latest_cookie_expiry : now + seconds;
}

std::optional< BrowserCookieUpdate > parseSetCookie(
	const std::string_view header,
	const ada::url_aggregator& url,
	const std::int64_t now )
{
	const auto pair_end { header.find( ';' ) };
	const auto pair { header.substr( 0, pair_end ) };
	const auto separator { pair.find( '=' ) };
	if ( separator == std::string_view::npos ) return std::nullopt;

	const auto name { network::trimHttpWhitespace( pair.substr( 0, separator ) ) };
	const auto value { network::trimHttpWhitespace( pair.substr( separator + 1 ) ) };
	if ( !network::isHeaderToken( name ) || !network::isCookieValue( value ) ) return std::nullopt;

	const std::string request_host { normalizeHostname( url.get_hostname() ) };
	BrowserCookieUpdate update {
		.name = std::string { name },
		.value = std::string { value },
		.domain = request_host,
		.path = defaultCookiePath( url.get_pathname() ),
		.host_only = true,
		.expires = std::nullopt
	};

	std::optional< std::int64_t > max_age;
	std::optional< std::int64_t > expires;
	const auto attributes { pair_end == std::string_view::npos ? std::string_view {} : header.substr( pair_end + 1 ) };
	for ( const auto field : attributes | std::views::split( ';' ) )
	{
		const std::string_view attribute { field };
		const auto equals { attribute.find( '=' ) };
		const auto key { network::trimHttpWhitespace( attribute.substr( 0, equals ) ) };
		const auto argument {
			equals == std::string_view::npos ?
				std::string_view {} :
				network::trimHttpWhitespace( attribute.substr( equals + 1 ) )
		};

		if ( network::equalsIgnoreCase( key, "Max-Age" ) )
		{
			if ( const auto parsed { parseMaxAge( argument, now ) } ) max_age = parsed;
		}
		else if ( network::equalsIgnoreCase( key, "Expires" ) )
		{
			const std::string date { argument };
			const auto parsed { curl_getdate( date.c_str(), nullptr ) };
			if ( parsed != -1 ) expires = std::min< std::int64_t >( parsed, latest_cookie_expiry );
		}
		else if ( network::equalsIgnoreCase( key, "Domain" ) )
		{
			auto domain { argument };
			if ( domain.starts_with( '.' ) ) domain.remove_prefix( 1 );
			if ( domain.ends_with( '.' ) ) domain.remove_suffix( 1 );
			if ( domain.empty() ) continue;

			auto normalized { normalizeCookieDomain( domain ) };
			if ( !normalized ) return std::nullopt;

			update.domain = std::move( *normalized );
			update.host_only = false;
		}
		else if ( network::equalsIgnoreCase( key, "Path" ) )
		{
			if ( network::isCookiePath( argument ) ) update.path = std::string { argument };
		}
	}

	if ( !update.host_only )
	{
		const bool address_host { url.host_type != ada::url_host_type::DEFAULT };
		const bool same_host { request_host == update.domain };
		const bool parent_domain {
			!address_host && update.domain.contains( '.' ) && request_host.ends_with( "." + update.domain )
		};
		if ( !same_host && !parent_domain ) return std::nullopt;
	}

	update.expires = max_age ? max_age : expires;
	if ( update.expires && *update.expires <= now ) update.value.reset();

	return update;
}

} // namespace idhan::downloader
