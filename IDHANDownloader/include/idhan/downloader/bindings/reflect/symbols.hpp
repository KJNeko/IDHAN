#pragma once

#include "Method.hpp"
#include "idhan/downloader/handles/JSObject.hpp"
#include "idhan/downloader/handles/ScopedJSAtom.hpp"

namespace idhan::js
{

inline std::expected< ScopedJSAtom, JSException > wellKnownSymbol(
	const std::shared_ptr< JSContext >& context,
	WellKnownSymbol key )
{
	const char* name {};
	switch ( key )
	{
		case WellKnownSymbol::iterator:
			name = "iterator";
			break;
		case WellKnownSymbol::asyncIterator:
			name = "asyncIterator";
			break;
		case WellKnownSymbol::toStringTag:
			name = "toStringTag";
			break;
		case WellKnownSymbol::none:
			return std::unexpected { JSException { "Expected a well-known symbol" } };
	}

	auto global_e { JSObject::global( context ) };
	if ( !global_e ) return std::unexpected { std::move( global_e.error() ) };

	auto symbol_e { global_e->getProperty( "Symbol" ).and_then( JSObject::fromValue ) };
	if ( !symbol_e ) return std::unexpected { std::move( symbol_e.error() ) };

	return symbol_e->getProperty( name ).and_then( ScopedJSAtom::fromValue );
}

} // namespace idhan::js
