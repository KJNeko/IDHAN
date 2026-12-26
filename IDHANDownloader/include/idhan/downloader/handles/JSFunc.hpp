#pragma once

#include "JSObject.hpp"

namespace idhan::js
{

class JSFunc : public JSObject
{
	explicit JSFunc( JSValueHandle value );

	[[nodiscard]] static std::expected< JSFunc, JSException > createNative(
		const std::shared_ptr< JSContext >& context,
		const char* name,
		JSCFunction* callback,
		int argument_count,
		JSCFunctionEnum kind );

  public:

	[[nodiscard]] static std::expected< JSFunc, JSException > fromValue( JSValueHandle value );
	[[nodiscard]] static std::expected< JSFunc, JSException > create(
		const std::shared_ptr< JSContext >& context,
		const char* name,
		JSCFunction* callback,
		int argument_count );
	[[nodiscard]] static std::expected< JSFunc, JSException > createConstructor(
		const std::shared_ptr< JSContext >& context,
		const char* name,
		JSCFunction* callback,
		int argument_count );
	[[nodiscard]] std::expected< JSValueHandle, JSException > call( int argc = 0, JSValueConst* argv = nullptr ) const;
	[[nodiscard]] std::expected< JSValueHandle, JSException > callWithReceiver(
		const JSValueHandle& receiver,
		int argc = 0,
		JSValueConst* argv = nullptr ) const;
	std::expected< void, JSException > setConstructor( const JSObject& prototype ) const;
};

} // namespace idhan::js
