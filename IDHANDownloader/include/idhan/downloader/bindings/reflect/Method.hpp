#pragma once
#include <meta>
#include <string>
#include <string_view>

namespace idhan::js
{

enum class WellKnownSymbol
{
	none,
	iterator,
	asyncIterator,
	toStringTag
};

constexpr const char* wellKnownSymbolName( const WellKnownSymbol symbol )
{
	switch ( symbol )
	{
		case WellKnownSymbol::iterator:
			return "iterator";
		case WellKnownSymbol::asyncIterator:
			return "asyncIterator";
		case WellKnownSymbol::toStringTag:
			return "toStringTag";
		case WellKnownSymbol::none:
			break;
	}

	return nullptr;
}

struct Method
{
	const char* m_name;
	WellKnownSymbol m_symbol;
	bool m_named;

	consteval explicit Method( std::string_view text, WellKnownSymbol symbol = WellKnownSymbol::none ) :
	  m_name( std::define_static_string( text ) ),
	  m_symbol( symbol ),
	  m_named( true )
	{}

	consteval explicit Method( WellKnownSymbol symbol ) :
	  Method( std::string { "[Symbol." } + wellKnownSymbolName( symbol ) + "]", symbol )
	{
		if ( symbol != WellKnownSymbol::iterator && symbol != WellKnownSymbol::asyncIterator )
			throw "Expected a well-known iterator symbol";

		m_named = false;
	}
};

} // namespace idhan::js
