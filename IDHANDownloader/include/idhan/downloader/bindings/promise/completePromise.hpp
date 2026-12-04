#pragma once

#include "idhan/downloader/IDHANJSRuntime.hpp"

namespace idhan::js
{

inline JSValueHandle completePromise(
	const std::shared_ptr< JSContext >& context,
	std::expected< JSValueHandle, JSException > value_e )
{
	const auto runtime { IDHANJSRuntime::fromContext( context.get() ) };
	auto promise_e { runtime->createPromise() };
	if ( !promise_e ) return { context, std::move( promise_e.error() ).raise( context.get() ) };

	auto& [ promise, pending ] { *promise_e };
	auto completed_e {
		value_e ? pending.resolve( std::move( *value_e ) ) : pending.reject( std::move( value_e.error() ) )
	};
	if ( !completed_e ) return { context, std::move( completed_e.error() ).raise( context.get() ) };

	return std::move( promise );
}

} // namespace idhan::js
