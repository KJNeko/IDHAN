#pragma once

#include <cstdint>

#include "JSObject.hpp"

namespace idhan::js
{

class JSArray : public JSObject
{
	explicit JSArray( JSValueHandle value );

  public:

	[[nodiscard]] static std::expected< JSArray, JSException > fromValue( JSValueHandle value );
	[[nodiscard]] static std::expected< JSArray, JSException > create( const std::shared_ptr< JSContext >& context );
	[[nodiscard]] std::expected< std::uint32_t, JSException > length() const;
	[[nodiscard]] std::expected< JSValueHandle, JSException > getElement( std::uint32_t index ) const;
	std::expected< void, JSException > setElement( std::uint32_t index, const JSValueHandle& value ) const;
};

} // namespace idhan::js
