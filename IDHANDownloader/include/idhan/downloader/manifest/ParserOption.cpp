#include "ParserOption.hpp"

#include <cmath>

#include "JsonDecodingValues.hpp"

using namespace idhan::downloader::manifest_json;

static void validateNumber( const element json, const std::string_view name, const double number )
{
	const auto minimum { optional< double >( json, "minimum" ) };
	if ( minimum && number < *minimum ) invalid( name, "default is below minimum" );


	if ( !optional< bool >( json, "integer" ).value_or( false ) ) return;


	if ( std::trunc( number ) != number || std::abs( number ) > static_cast< double >( js_max_safe_integer ) )
	{
		invalid( name, "default must be a safe integer" );
	}
}

ParserOption::ParserOption( const element json ) : m_name { read< std::string >( json, "name" ) }
{
	// The SDK applies defaults. The host only needs the OAuth switch after validation.
	(void)read< std::string >( json, "description" );
	const auto type { read< std::string >( json, "type" ) };
	const auto value { required( json, "default" ) };


	if ( type == "boolean" )
	{
		m_boolean_default = decode< bool >( value );
	}
	else if ( type == "number" )
	{
		validateNumber( json, m_name, decode< double >( value ) );
	}
	else if ( type == "string" )
	{
		(void)decode< std::string >( value );
	}
	else if ( type == "string[]" )
	{
		(void)array< std::string >( value );
	}
	else
	{
		invalid( m_name, "unsupported option type" );
	}
}
