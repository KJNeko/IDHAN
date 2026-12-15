#pragma once

#include <folly/coro/Task.h>

#include <ada.h>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace idhan::downloader
{

//! 9999-12-31T23:59:59Z, the latest expiry a stored cookie may have.
inline constexpr std::int64_t latest_cookie_expiry { 253402300799 };

struct BrowserCookie
{
	std::string name;
	std::string value;
	std::string domain;
	std::string path;
	bool host_only {};
	std::optional< std::int64_t > expires;
};

// A value of nullopt deletes the cookie. A missing expiry keeps it until it is replaced.
struct BrowserCookieUpdate
{
	std::string name;
	std::optional< std::string > value;
	std::string domain;
	std::string path;
	bool host_only {};
	std::optional< std::int64_t > expires;
};

class BrowserCookieStore
{
  public:

	virtual ~BrowserCookieStore() = default;

	[[nodiscard]] virtual folly::coro::Task<> storeBrowserCookies( std::vector< BrowserCookieUpdate > updates ) = 0;
};

class BrowserCookies
{
	mutable std::mutex m_mutex {};
	std::vector< BrowserCookie > m_entries;
	std::weak_ptr< BrowserCookieStore > m_store;

  public:

	const std::string origin;

	BrowserCookies(
		std::string origin,
		std::vector< BrowserCookie > entries,
		std::weak_ptr< BrowserCookieStore > store );

	[[nodiscard]] std::string header( std::string_view path, std::int64_t now ) const;

	[[nodiscard]] std::vector< BrowserCookieUpdate > apply( std::vector< BrowserCookieUpdate > updates );

	[[nodiscard]] std::shared_ptr< BrowserCookieStore > store() const { return m_store.lock(); }
};

//! Returns the normalized hostname a cookie for the domain is stored under, without a leading dot.
[[nodiscard]] std::optional< std::string > normalizeCookieDomain( std::string_view domain );

[[nodiscard]] std::optional< BrowserCookieUpdate > parseSetCookie(
	std::string_view header,
	const ada::url_aggregator& url,
	std::int64_t now );

} // namespace idhan::downloader
