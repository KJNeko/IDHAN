#pragma once

#include <memory>
#include <string_view>
#include <utility>

#include "idhan/downloader/handles/JSObject.hpp"

namespace idhan::downloader
{

inline js::JSObject objectOf( js::JSValueHandle value )
{
	return js::requireJS( js::JSObject::fromValue( std::move( value ) ) );
}

inline js::JSValueHandle stringValue( const std::shared_ptr< JSContext >& context, const std::string_view text )
{
	return js::requireJS( js::JSValueHandle::fromString( context, text ) );
}

} // namespace idhan::downloader
