#include "URLSearchParams.hpp"

#include <bit>
#include <utility>

void URLSearchParams::updateURL()
{
	if ( !m_url ) return;

	m_url->url.set_search( m_url->params.to_string() );
}

std::unique_ptr< URLSearchParams > URLSearchParams::linked( std::shared_ptr< idhan::js::URLState > state )
{
	auto result { std::make_unique< URLSearchParams >() };
	result->m_url = std::move( state );
	return result;
}

ada::url_search_params& URLSearchParams::list()
{
	return m_url ? m_url->params : m_detached;
}

const ada::url_search_params& URLSearchParams::list() const
{
	return m_url ? m_url->params : m_detached;
}

uint64_t URLSearchParams::size() const
{
	return list().size();
}

static bool isJSNumberOverflow( const std::uint64_t count )
{
	if ( count == 0 ) return false;

	// JS number has 53 bits of integer precision.
	constexpr int js_integer_precision { 53 };
	const int significant_bits { std::bit_width( count ) - std::countr_zero( count ) };
	return significant_bits > js_integer_precision;
}

double URLSearchParams::sizeJS() const
{
	if ( isJSNumberOverflow( list().size() ) ) throw std::overflow_error( "URLSearchParams::sizeJS" );

	return static_cast< double >( list().size() );
}

void URLSearchParams::append( const std::string& name, const std::string& value )
{
	list().append( name, value );
	updateURL();
}

void URLSearchParams::remove( const std::string& name, const std::optional< std::string >& value )
{
	if ( value.has_value() )
	{
		list().remove( name, value.value() );
	}
	else
	{
		list().remove( name );
	}

	updateURL();
}

std::optional< std::string > URLSearchParams::get( const std::string& name )
{
	const auto value { list().get( name ) };

	if ( !value.has_value() ) return std::nullopt;

	return std::string { value.value() };
}

std::vector< std::string > URLSearchParams::getAll( const std::string& name )
{
	return list().get_all( name );
}

bool URLSearchParams::has( const std::string& name, const std::optional< std::string >& value )
{
	if ( value.has_value() ) return list().has( name, value.value() );

	return list().has( name );
}

void URLSearchParams::set( const std::string& name, const std::string& value )
{
	list().set( name, value );
	updateURL();
}

void URLSearchParams::sort()
{
	list().sort();
	updateURL();
}
