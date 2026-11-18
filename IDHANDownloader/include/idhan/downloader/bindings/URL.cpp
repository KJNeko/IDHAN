#include "URL.hpp"

URL::URL( const std::string& input )
{
	auto parsed_e { ada::parse< ada::url_aggregator >( input ) };

	if ( !parsed_e ) throw std::invalid_argument { "Invalid URL" };

	m_url = std::move( parsed_e.value() );
}

URL::URL( const std::string& input, const std::optional< std::string >& base )
{
	if ( !base.has_value() )
	{
		auto parsed_e { ada::parse< ada::url_aggregator >( input ) };

		if ( !parsed_e ) throw std::invalid_argument { "Invalid URL" };

		m_url = std::move( parsed_e.value() );
	}
	else
	{
		auto base_e { ada::parse< ada::url_aggregator >( *base ) };

		if ( !base_e ) throw std::invalid_argument { "Invalid base URL" };

		auto parsed_e { ada::parse< ada::url_aggregator >( input, &base_e.value() ) };

		if ( !parsed_e ) throw std::invalid_argument { "Invalid URL" };

		m_url = std::move( parsed_e.value() );
	}
}

std::optional< URL > URL::parse( const std::string& input, const std::optional< std::string >& base )
{
	std::optional< ada::url_aggregator > parsed_base;

	if ( base.has_value() )
	{
		auto base_e { ada::parse< ada::url_aggregator >( base.value() ) };

		if ( !base_e.has_value() ) return std::nullopt;

		parsed_base.emplace( std::move( base_e.value() ) );
	}

	const ada::url_aggregator* base_ptr { parsed_base.has_value() ? &parsed_base.value() : nullptr };

	auto parsed_e { ada::parse< ada::url_aggregator >( input, base_ptr ) };

	if ( !parsed_e.has_value() ) return std::nullopt;

	return URL( std::move( parsed_e.value() ) );
}