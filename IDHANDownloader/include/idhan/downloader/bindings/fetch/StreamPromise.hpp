#pragma once

#include "idhan/downloader/bindings/promise/completePromise.hpp"
#include "idhan/downloader/handles/JSObject.hpp"

namespace idhan::js::fetch
{

inline JSValueHandle completeStreamPromise(
	const std::shared_ptr< JSContext >& context,
	std::expected< JSValueHandle, JSException > value_e )
{
	return completePromise( context, std::move( value_e ) );
}

inline JSValueHandle rejectStreamPromise( const JSObject& receiver, const char* message )
{
	const auto& context { receiver.context() };
	return completeStreamPromise( context, std::unexpected { JSException::typeError( context, message ) } );
}

} // namespace idhan::js::fetch
