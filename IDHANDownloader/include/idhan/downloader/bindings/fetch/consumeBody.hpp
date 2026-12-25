#pragma once

#include <concepts>
#include <memory>
#include <utility>

#include "BufferedResponse.hpp"
#include "ByteStreamSource.hpp"
#include "ReadableStream.hpp"
#include "idhan/downloader/bindings/promise/completePromise.hpp"
#include "idhan/downloader/bindings/promise/startPromise.hpp"

namespace idhan::js
{

// Installing global methods reflects over idhan::js::fetch, which must not contain templates.
// A null body reads as empty and never becomes used.
JSValueHandle consumeBody(
	const JSObject& receiver,
	const std::shared_ptr< fetch::ReadableStream >& body,
	std::invocable< std::shared_ptr< fetch::ByteStreamSource > > auto read )
{
	auto source { body ? body->consume() : fetch::emptySource() };
	if ( !source ) return rejectPromise( receiver, "Body is already used or locked" );

	return startPromise( receiver.context(), read( std::move( source ) ) );
}

} // namespace idhan::js
