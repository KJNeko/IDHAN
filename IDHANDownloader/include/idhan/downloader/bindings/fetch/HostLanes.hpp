#pragma once

#include <json/json.h>

#include <cstddef>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>

#include "HostLanePolicy.hpp"

namespace idhan::network
{

[[nodiscard]] Json::Value describeHostLanePolicy( const HostLanePolicy& policy );

class HostLanes
{
  public:

	struct Assignment
	{
		std::string key;
		HostLanePolicy policy;
	};

	void add( std::string_view host, bool share_subdomains, HostLanePolicy policy );
	void merge( HostLanes lanes );
	[[nodiscard]] Json::Value rateLimits() const;
	[[nodiscard]] Assignment resolve( std::string_view hostname ) const;

  private:

	struct Entry
	{
		bool include_subdomains {};
		HostLanePolicy policy {};
	};

	struct Hash
	{
		using is_transparent = void;

		std::size_t operator()( const std::string_view text ) const noexcept
		{
			return std::hash< std::string_view > {}( text );
		}
	};

	std::unordered_map< std::string, Entry, Hash, std::equal_to<> > m_hosts {};
};

} // namespace idhan::network
