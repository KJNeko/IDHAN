#pragma once

#include <map>
#include <optional>
#include <string>

#include "../reflect/Method.hpp"

namespace idhan::js
{

class Headers
{
	std::map< std::string, std::string > values;

  public:

	[[= js::Method( "set" )]] void set( const std::string& name, std::string value )
	{
		values.insert_or_assign( name, value );
	}

	[[= js::Method( "get" )]] std::optional< std::string > get( const std::string& name ) const
	{
		return values.at( name );
	}
};

} // namespace idhan::js
