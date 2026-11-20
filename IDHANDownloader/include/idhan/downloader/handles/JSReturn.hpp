#pragma once

#include <memory>
#include <string>

#include "fgl/defines.hpp"
#include "quickjs.h"

namespace idhan::js
{

class IDHANJSRuntime;

//! Owns one reference to a JSValue. Does not keep its runtime alive; it must be destroyed before the runtime.
struct JSReturn
{
	std::shared_ptr< IDHANJSRuntime > m_ctx {};
	JSValue m_value { JS_UNDEFINED };

	FGL_DELETE_COPY( JSReturn );

	JSReturn() = default;
	explicit JSReturn( const std::weak_ptr< IDHANJSRuntime >& ctx );
	JSReturn( const std::weak_ptr< IDHANJSRuntime >& ctx, JSValue value );

	JSReturn( JSReturn&& other ) noexcept;
	JSReturn( JSContext* ctx, JSValue value );
	JSReturn& operator=( JSReturn&& other ) noexcept;

	[[nodiscard]] bool isBool() const;
	[[nodiscard]] bool isException() const;
	[[nodiscard]] bool isUndefined() const;
	[[nodiscard]] bool isNull() const;
	[[nodiscard]] bool isObject() const;
	[[nodiscard]] bool isString() const;
	[[nodiscard]] bool isArray() const;
	[[nodiscard]] bool isFunction() const;
	[[nodiscard]] JSReturn stringifyJson() const;
	[[nodiscard]] std::string toString() const;

	[[nodiscard]] bool toBool();

	// Missing properties remain JS_UNDEFINED; access exceptions throw.
	[[nodiscard]] JSReturn getProperty( const char* name ) const;
	[[nodiscard]] int setProperty( const char* name, const JSReturn& value ) const;

	//! Throws when the runtime no longer exists.
	[[nodiscard]] std::shared_ptr< IDHANJSRuntime > runtime() const;
	[[nodiscard]] JSValue dupValue() const;
	[[nodiscard]] JSValue release() noexcept;
	//! Adopts value and returns the previous value, which the caller now owns.
	[[nodiscard]] JSValue exchange( JSValue value ) noexcept;

	~JSReturn();

  private:

	void freeValue() noexcept;
};

} // namespace idhan::js