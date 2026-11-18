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
