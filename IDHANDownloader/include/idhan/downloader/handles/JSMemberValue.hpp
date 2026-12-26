#pragma once

#include "JSValueHandle.hpp"
#include "quickjs.h"

namespace idhan::js
{

class JSMemberValue
{
	JSRuntime* m_runtime {};
	JSValue m_value { JS_UNDEFINED };

	void freeValue() noexcept;

  public:

	JSMemberValue() = default;
	JSMemberValue( const JSMemberValue& ) = delete;
	JSMemberValue& operator=( const JSMemberValue& ) = delete;
	JSMemberValue( JSMemberValue&& other ) noexcept;
	JSMemberValue& operator=( JSMemberValue&& other ) noexcept;
	explicit JSMemberValue( const JSValueHandle& value );
	~JSMemberValue();

	[[nodiscard]] JSValueConst get() const noexcept;
	[[nodiscard]] JSValueHandle duplicate( JSContext* context ) const;
	void mark( JSRuntime* runtime, JS_MarkFunc* mark_func ) const;
};

} // namespace idhan::js