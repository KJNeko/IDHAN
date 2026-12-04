#include "URL.hpp"

#include <expected>

static std::expected< ada::url_aggregator, const char* > parseAgainst(
	const std::string& input,
	const std::optional< std::string >& base )
{
	std::optional< ada::url_aggregator > parsed_base;

	if ( base.has_value() )
	{
		auto base_e { ada::parse< ada::url_aggregator >( base.value() ) };

		if ( !base_e.has_value() ) return std::unexpected { "Invalid base URL" };

		parsed_base.emplace( std::move( base_e.value() ) );
	}

	const ada::url_aggregator* base_ptr { parsed_base.has_value() ? &parsed_base.value() : nullptr };

	auto parsed_e { ada::parse< ada::url_aggregator >( input, base_ptr ) };

	if ( !parsed_e.has_value() ) return std::unexpected { "Invalid URL" };

	return std::move( parsed_e.value() );
}

URL::URL( const std::string& input, const std::optional< std::string >& base )
{
	auto parsed_e { parseAgainst( input, base ) };

	if ( !parsed_e.has_value() ) throw std::invalid_argument { parsed_e.error() };

	m_state = std::make_shared< idhan::js::URLState >( std::move( parsed_e.value() ) );
	m_search_params = URLSearchParams::linked( m_state );
}

std::optional< URL > URL::parse( const std::string& input, const std::optional< std::string >& base )
{
	auto parsed_e { parseAgainst( input, base ) };

	if ( !parsed_e.has_value() ) return std::nullopt;

	return URL( std::move( parsed_e.value() ) );
}

bool URL::canParse( const std::string& input, const std::optional< std::string >& base )
{
	return parse( input, base ).has_value();
}

URL::URL( URL&& other ) noexcept :
  m_state( std::move( other.m_state ) ),
  m_search_params( std::move( other.m_search_params ) )
{}

URL::~URL()
{}
