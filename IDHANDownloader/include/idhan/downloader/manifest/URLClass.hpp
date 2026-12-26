#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <simdjson.h>
#include <string>
#include <string_view>
#include <vector>

#include "RequestRate.hpp"
#include "URLClassHost.hpp"
#include "URLPattern.hpp"
#include "idhan/downloader/URLIdentity.hpp"

struct URLMatch
{
	std::string url_class;
	std::string pattern;
	std::optional< std::string > generator;
	URLCaptures captures;
	idhan::downloader::URLIdentity identity;
};

struct URLClass
{
	[[nodiscard]] bool matchesHost( const ada::url_aggregator& url ) const;
	std::optional< URLMatch > tryMatch( const ada::url_aggregator& url );
	std::optional< URLMatch > matchPatterns( const ada::url_aggregator& url );
	[[nodiscard]] bool dropsQueryParameter( std::string_view name ) const;
	[[nodiscard]] idhan::downloader::URLIdentity identity(
		const ada::url_aggregator& url,
		const std::function< bool( std::string_view ) >& keep,
		bool keep_fragment ) const;
	explicit URLClass( simdjson::dom::element json );

	std::string m_id;
	std::uint64_t m_version {};
	std::vector< URLClassHost > m_hosts;
	RequestRatePolicy m_request_rate {};
	std::optional< std::string > m_user_agent {};
	std::optional< std::string > m_parser {};
	std::vector< URLPattern > m_url_patterns;
	bool m_sort_query;
	bool m_compare_fragment;
	std::vector< std::string > m_remove_query;
	std::vector< std::string > m_ephemeral_query;
};
