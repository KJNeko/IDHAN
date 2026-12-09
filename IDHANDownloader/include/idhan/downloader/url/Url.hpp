#pragma once

#include <ada.h>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace idhan::downloader
{

//! Suppresses URL transformation logs on this thread for a synchronous operation.
class ScopedUrlChangeLogSuppression
{
	bool m_previous;

  public:

	ScopedUrlChangeLogSuppression() noexcept;
	~ScopedUrlChangeLogSuppression();
	ScopedUrlChangeLogSuppression( const ScopedUrlChangeLogSuppression& ) = delete;
	ScopedUrlChangeLogSuppression& operator=( const ScopedUrlChangeLogSuppression& ) = delete;
};

struct QueryField
{
	//! Percent-decoded parameter name.
	std::string name;
	std::string_view raw_name;
	std::string_view field;
};

//! Splits a URL search string such as "?a=1&b" into fields that keep their original spelling.
[[nodiscard]] std::vector< QueryField > queryFields( std::string_view search );

[[nodiscard]] std::optional< ada::url_aggregator > parseUrl( std::string_view url );
[[nodiscard]] ada::url_aggregator normalizeQuery( ada::url_aggregator url, bool sort = true );
[[nodiscard]] ada::url_aggregator canonicalizeUrl(
	ada::url_aggregator url,
	bool sort,
	const std::function< bool( std::string_view ) >& keep,
	bool keep_fragment = true );

} // namespace idhan::downloader
