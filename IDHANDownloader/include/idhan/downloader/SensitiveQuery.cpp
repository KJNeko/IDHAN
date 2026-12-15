#include "SensitiveQuery.hpp"

#include <algorithm>
#include <cctype>
#include <mutex>
#include <ranges>
#include <set>
#include <shared_mutex>
#include <string_view>

#include "HttpUrl.hpp"
#include "bindings/fetch/HttpSyntax.hpp"
#include "url/Url.hpp"

namespace idhan::downloader
{

static std::shared_mutex sensitive_mutex;
static std::set< std::string, std::less<> > sensitive_parameters;

void addSensitiveQueryParameters( const std::span< const std::string > names )
{
	const std::unique_lock lock { sensitive_mutex };
	sensitive_parameters.insert( names.begin(), names.end() );
}

static std::optional< std::string > redactedUrl( const ada::url_aggregator& url )
{
	const auto fields { queryFields( url.get_search() ) };
	const std::shared_lock lock { sensitive_mutex };
	const auto is_sensitive {
		[ & ]( const QueryField& field ) { return sensitive_parameters.contains( field.name ); }
	};

	const bool has_secret { url.has_credentials() || url.has_hash() || std::ranges::any_of( fields, is_sensitive ) };
	if ( !has_secret ) return std::nullopt;

	std::string safe { url.get_protocol() };
	safe += "//";
	if ( url.has_credentials() ) safe += "<redacted>@";
	safe += url.get_host();
	safe += url.get_pathname();

	std::string query;
	for ( const auto& field : fields )
	{
		query += query.empty() ? '?' : '&';
		if ( is_sensitive( field ) )
		{
			query += field.raw_name;
			query += "=<redacted>";
		}
		else
			query += field.field;
	}
	safe += query;
	if ( url.has_hash() ) safe += "#<redacted>";

	return safe;
}

static std::size_t findUrlStart( const std::string_view text, const std::size_t from )
{
	for ( auto start { from }; start < text.size(); ++start )
	{
		if ( std::tolower( static_cast< unsigned char >( text[ start ] ) ) != 'h' ) continue;

		const auto rest { text.substr( start ) };
		if ( network::equalsIgnoreCase( rest.substr( 0, 7 ), "http://" )
		     || network::equalsIgnoreCase( rest.substr( 0, 8 ), "https://" ) )
			return start;
	}

	return std::string_view::npos;
}

std::optional< std::string > redactUrls( const std::string_view text )
{
	const auto ends_url {
		[]( const char character )
		{
			constexpr std::string_view delimiters { " \"'<>`" };
			return network::isControlCharacter( static_cast< unsigned char >( character ) )
		        || delimiters.contains( character );
		}
	};

	std::optional< std::string > redacted {};
	std::size_t copied {};

	for ( auto start { findUrlStart( text, 0 ) }; start != std::string_view::npos; )
	{
		const auto rest { text.substr( start ) };
		const std::string_view spelling { rest.begin(), std::ranges::find_if( rest, ends_url ) };
		const auto end { start + spelling.size() };

		const bool may_hold_secret { spelling.find_first_of( "@?#" ) != std::string_view::npos };
		const auto parsed { may_hold_secret ? tryParseHttpUrl( spelling ) : std::nullopt };
		const auto safe { parsed ? redactedUrl( *parsed ) : std::nullopt };
		if ( safe )
		{
			if ( !redacted ) redacted.emplace().reserve( text.size() );
			redacted->append( text.substr( copied, start - copied ) );
			redacted->append( *safe );
			copied = end;
		}

		start = findUrlStart( text, end );
	}

	if ( redacted ) redacted->append( text.substr( copied ) );
	return redacted;
}

} // namespace idhan::downloader
