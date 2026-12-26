#pragma once

#include <folly/String.h>

#include <map>
#include <optional>
#include <string>
#include <utility>

#include "../reflect/Constructor.hpp"
#include "../reflect/Method.hpp"

namespace idhan::js
{

class Headers
{
	std::map< std::string, std::string > values {};

	static std::string normalized( std::string name )
	{
		folly::toLowerAscii( name );
		return name;
	}

  public:

	[[= Constructor {}]] Headers() = default;

	[[= js::Method( "set" )]] void set( const std::string& name, std::string value )
	{
		values.insert_or_assign( normalized( name ), std::move( value ) );
	}

	[[= js::Method( "get" )]] std::optional< std::string > get( const std::string& name ) const
	{
		const auto found { values.find( normalized( name ) ) };
		if ( found == values.end() ) return std::nullopt;

		return found->second;
	}

	[[nodiscard]] const std::map< std::string, std::string >& entries() const noexcept { return values; }
};

} // namespace idhan::js
