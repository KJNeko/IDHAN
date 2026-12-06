#pragma once

#include <ada.h>
#include <functional>
#include <optional>
#include <string_view>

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

[[nodiscard]] std::optional< ada::url_aggregator > parseUrl( std::string_view url );
[[nodiscard]] ada::url_aggregator normalizeQuery( ada::url_aggregator url, bool sort = true );
[[nodiscard]] ada::url_aggregator filterQueryParameters(
	ada::url_aggregator url,
	const std::function< bool( std::string_view ) >& keep );
[[nodiscard]] ada::url_aggregator canonicalizeUrl(
	ada::url_aggregator url,
	bool sort,
	const std::function< bool( std::string_view ) >& keep,
	bool keep_fragment = true );

} // namespace idhan::downloader
