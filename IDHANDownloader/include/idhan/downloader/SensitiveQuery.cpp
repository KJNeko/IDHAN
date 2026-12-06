#include "SensitiveQuery.hpp"

#include <functional>
#include <mutex>
#include <set>
#include <string_view>

#include "url/Url.hpp"

namespace idhan::downloader
{

static std::mutex sensitive_mutex;
static std::set< std::string, std::less<> > sensitive_parameters;

void addSensitiveQueryParameters( const std::span< const std::string > names )
{
	const std::lock_guard lock { sensitive_mutex };
	sensitive_parameters.insert( names.begin(), names.end() );
}

std::string logSafeUrl( const ada::url_aggregator& url, const bool mark_redactions )
{
	const std::lock_guard lock { sensitive_mutex };
	auto redacted { filterQueryParameters(
		url, []( const std::string_view name ) { return !sensitive_parameters.contains( name ); } ) };
	const bool query_redacted { redacted.get_search() != url.get_search() };
	if ( redacted.has_credentials() )
	{
		redacted.set_password( "" );
		redacted.set_username( "" );
	}
	redacted.set_hash( "" );

	std::string label { redacted.get_href() };
	if ( mark_redactions && url.has_hash() ) label += "#<redacted>";
	if ( mark_redactions && query_redacted ) label += " [query redacted]";
	return label;
}

} // namespace idhan::downloader
