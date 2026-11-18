#pragma once

#include <memory>
#include <string>

#include "fgl/defines.hpp"
#include "quickjs.h"

class IDHANJSRuntime;

struct JSReturn
{
	std::shared_ptr< IDHANJSRuntime > m_ctx { nullptr };
	JSValue m_value { JS_UNDEFINED };

	FGL_DELETE_COPY( JSReturn );

	JSReturn() = default;
	explicit JSReturn( std::shared_ptr< IDHANJSRuntime > ctx );
	JSReturn( std::shared_ptr< IDHANJSRuntime > ctx, JSValue value );
	// Adopts a value from one of our managed callback contexts and retains its runtime.
	JSReturn( JSContext* context, JSValue value );

	JSReturn( JSReturn&& other ) noexcept;
	JSReturn& operator=( JSReturn&& other ) noexcept;

	[[nodiscard]] bool isException() const;
	[[nodiscard]] bool isUndefined() const;
	[[nodiscard]] bool isNull() const;
	[[nodiscard]] bool isObject() const;
	[[nodiscard]] bool isString() const;
	[[nodiscard]] bool isArray() const;
	[[nodiscard]] bool isFunction() const;
	[[nodiscard]] JSReturn stringifyJson() const;
	[[nodiscard]] std::string toString() const;

	// Missing properties remain JS_UNDEFINED; access exceptions throw.
	[[nodiscard]] JSReturn getProperty( const char* name ) const;
	[[nodiscard]] int setProperty( const char* name, const JSReturn& value ) const;

	[[nodiscard]] JSValue dupValue() const;
	[[nodiscard]] JSValue release() noexcept;

	~JSReturn();
};
