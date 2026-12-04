#pragma once

#include <functional>
#include <utility>

#include "idhan/downloader/bindings/conversions/convertFromJS.hpp"

namespace idhan::js
{

// Read one field at a time so callers can preserve getter order and validate dependent fields.
template < typename Convert, typename... Args >
auto readOption( const JSObject& options, const char* name, Convert&& convert, Args&&... args )
	-> std::invoke_result_t< Convert, Args..., const JSValueHandle& >
{
	auto value_e { options.getProperty( name ) };
	if ( !value_e ) return std::unexpected { std::move( value_e.error() ) };

	return std::invoke(
		std::forward< Convert >( convert ), std::forward< Args >( args )..., std::as_const( *value_e ) );
}

template < typename T >
std::expected< T, JSException > readOption( const JSObject& options, const char* name )
{
	auto value_e { options.getProperty( name ) };
	if ( !value_e ) return std::unexpected { std::move( value_e.error() ) };

	return convertFromJS< T >( options.context().get(), value_e->get() );
}

} // namespace idhan::js
