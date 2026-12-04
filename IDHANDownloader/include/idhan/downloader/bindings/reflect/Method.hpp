#pragma once
#include <cstddef>
#include <meta>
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

struct Method
{
	const char* m_name;
	std::size_t length;
	WellKnownSymbol m_symbol;
	bool m_named;

	consteval explicit Method( std::string_view text, WellKnownSymbol symbol = WellKnownSymbol::none ) :
	  m_name( std::define_static_string( text ) ),
	  length( text.size() ),
	  m_symbol( symbol ),
	  m_named( true )
	{}

	consteval explicit Method( WellKnownSymbol symbol ) :
	  Method( symbol == WellKnownSymbol::iterator ? "[Symbol.iterator]" : "[Symbol.asyncIterator]", symbol )
	{
		if ( symbol != WellKnownSymbol::iterator && symbol != WellKnownSymbol::asyncIterator )
			throw "Expected a well-known iterator symbol";

		m_named = false;
	}
};

} // namespace idhan::js
