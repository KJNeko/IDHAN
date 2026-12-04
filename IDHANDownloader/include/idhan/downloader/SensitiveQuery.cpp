#include "SensitiveQuery.hpp"

#include <functional>
#include <mutex>
#include <set>
#include <string_view>

#include "URLIdentity.hpp"

namespace idhan::downloader
{

static std::mutex sensitive_mutex;
static std::set< std::string, std::less<> > sensitive_parameters;

void addSensitiveQueryParameters( const std::span< const std::string > names )
{
	const std::lock_guard lock { sensitive_mutex };
	sensitive_parameters.insert( names.begin(), names.end() );
}

std::string logSafeUrl( const ada::url_aggregator& url )
{
	const std::lock_guard lock { sensitive_mutex };
	const auto redacted { normalizeQuery(
		url, false, []( const std::string_view name ) { return !sensitive_parameters.contains( name ); } ) };
	return std::string { redacted.get_origin() } + std::string { redacted.get_pathname() }
	     + std::string { redacted.get_search() };
}

} // namespace idhan::downloader
