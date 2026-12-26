#pragma once

#include <expected>
#include <memory>
#include <string>
#include <string_view>

#include "quickjs.h"

namespace idhan::js
{

class IDHANJSRuntime;
class JSException;

class JSValueHandle
{
	std::shared_ptr< JSContext > m_context {};
	JSValue m_value { JS_UNDEFINED };

	void freeValue() const noexcept;

  protected:

	[[nodiscard]] static std::expected< JSValueHandle, JSException > checked(
		const std::shared_ptr< JSContext >& context,
		JSValue value );
	[[nodiscard]] static std::expected< void, JSException > checkedStatus(
		const std::shared_ptr< JSContext >& context,
		int status,
		const char* message );
	[[nodiscard]] std::expected< void, JSException > requireSameRuntime( const JSValueHandle& value ) const;

  public:

	JSValueHandle() = default;
	JSValueHandle( const JSValueHandle& ) = delete;
	JSValueHandle& operator=( const JSValueHandle& ) = delete;
	JSValueHandle( JSValueHandle&& other ) noexcept;
	JSValueHandle& operator=( JSValueHandle&& other ) noexcept;

	explicit JSValueHandle( std::shared_ptr< JSContext > context );
	JSValueHandle( std::shared_ptr< JSContext > context, JSValue value );
	explicit JSValueHandle( const std::shared_ptr< IDHANJSRuntime >& runtime );
	JSValueHandle( const std::shared_ptr< IDHANJSRuntime >& runtime, JSValue value );
	JSValueHandle( JSContext* context, JSValue value );
	~JSValueHandle();

	[[nodiscard]] const std::shared_ptr< JSContext >& context() const noexcept;
	[[nodiscard]] JSValueConst get() const noexcept;
	[[nodiscard]] static JSValueHandle duplicateOf( JSContext* context, JSValueConst value );
	[[nodiscard]] static std::expected< JSValueHandle, JSException > fromString(
		const std::shared_ptr< JSContext >& context,
		std::string_view text );
	[[nodiscard]] JSValueHandle duplicate() const;
	[[nodiscard]] JSValue dupValue() const;
	[[nodiscard]] JSValue release() noexcept;

	[[nodiscard]] bool isBool() const;
	[[nodiscard]] bool isException() const;
	[[nodiscard]] bool isUndefined() const;
	[[nodiscard]] bool isNull() const;
	[[nodiscard]] bool isNullish() const;
	[[nodiscard]] bool isObject() const;
	[[nodiscard]] bool isString() const;
	[[nodiscard]] std::expected< bool, JSException > isArray() const;
	[[nodiscard]] bool isFunction() const;
	[[nodiscard]] std::expected< JSValueHandle, JSException > stringifyJson() const;
	[[nodiscard]] std::expected< std::string, JSException > toString() const;
	[[nodiscard]] bool toBool() const;
};

} // namespace idhan::js

#include "JSException.hpp"
