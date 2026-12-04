#pragma once

#include "idhan/downloader/bindings/promise/completePromise.hpp"

namespace idhan::js
{

// Convert argument and result errors to rejections for this method.
struct PromiseResult
{};

inline JSValue promiseBindingResult( JSContext* ctx, JSValue result )
{
	if ( !JS_IsException( result ) && static_cast< int >( JS_PromiseState( ctx, result ) ) >= 0 ) return result;

	const auto context { IDHANJSRuntime::fromContext( ctx )->sharedContext() };
	if ( JS_IsException( result ) )
		return completePromise( context, std::unexpected { JSException::take( context ) } ).release();

	return completePromise( context, JSValueHandle { context, result } ).release();
}

} // namespace idhan::js
