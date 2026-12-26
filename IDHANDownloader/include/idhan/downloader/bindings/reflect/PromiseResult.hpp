#pragma once

#include "idhan/downloader/bindings/promise/completePromise.hpp"

namespace idhan::js
{

// Convert argument and result errors to rejections for this method.
struct PromiseResult
{};

inline JSValue promiseBindingResult( JSContext* ctx, JSValue result )
{
	const bool is_exception { JS_IsException( result ) != 0 };
	const bool is_promise { !is_exception && static_cast< int >( JS_PromiseState( ctx, result ) ) >= 0 };

	if ( is_promise ) return result;

	const auto context { IDHANJSRuntime::fromContext( ctx )->sharedContext() };

	if ( is_exception ) return completePromise( context, std::unexpected { JSException::take( context ) } ).release();

	return completePromise( context, JSValueHandle { context, result } ).release();
}

} // namespace idhan::js
