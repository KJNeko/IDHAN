#pragma once

#include <functional>
#include <utility>
#include <vector>

#include "JSValueHandle.hpp"
#include "ScopedJSAtom.hpp"

namespace idhan::js
{

class JSFunc;
class JSMethod;

class JSObject : public JSValueHandle
{
	[[nodiscard]] std::expected< ScopedJSAtom, JSException > atomOf( const char* name ) const;
	std::expected< void, JSException > defineAccessor( const char* name, const JSFunc& accessor, int accessor_flag )
		const;

  protected:

	explicit JSObject( JSValueHandle value );

  public:

	[[nodiscard]] static std::expected< JSObject, JSException > fromValue( JSValueHandle value );

	[[nodiscard]] static std::expected< JSObject, JSException > create( const std::shared_ptr< JSContext >& context );
	[[nodiscard]] static std::expected< JSObject, JSException > createWithPrototype( const JSValueHandle& prototype );
	[[nodiscard]] static std::expected< JSObject, JSException > createClassObject(
		const std::shared_ptr< JSContext >& context,
		const JSValueHandle& prototype,
		JSClassID class_id );
	[[nodiscard]] static std::expected< JSObject, JSException > global( const std::shared_ptr< JSContext >& context );

	[[nodiscard]] std::expected< JSValueHandle, JSException > getProperty( JSAtom atom ) const;
	[[nodiscard]] std::expected< JSValueHandle, JSException > getProperty( const char* name ) const;
	[[nodiscard]] std::expected< std::vector< ScopedJSAtom >, JSException > ownKeys() const;
	[[nodiscard]] std::expected< bool, JSException > isOwnEnumerable( JSAtom atom ) const;
	std::expected< void, JSException > forEachOwnEnumerable(
		const std::function< std::expected< void, JSException >( const JSValueHandle& key, JSAtom atom ) >& visit )
		const;
	[[nodiscard]] std::expected< JSValueHandle, JSException > getPrototype() const;
	[[nodiscard]] std::expected< JSMethod, JSException > getMethod( JSAtom atom ) const;
	[[nodiscard]] std::expected< JSMethod, JSException > getMethod( const char* name ) const;
	std::expected< void, JSException > setProperty( const char* name, const JSValueHandle& value ) const;
	std::expected< void, JSException > defineProperty(
		JSAtom atom,
		const JSValueHandle& value,
		int flags = JS_PROP_C_W_E ) const;
	std::expected< void, JSException > defineProperty(
		const char* name,
		const JSValueHandle& value,
		int flags = JS_PROP_C_W_E ) const;
	std::expected< void, JSException > defineMethod( const char* name, JSCFunction* callback, int argument_count )
		const;
	std::expected< void, JSException > defineTag( JSAtom atom, const char* tag ) const;
	std::expected< void, JSException > defineGetter( const char* name, const JSFunc& getter ) const;
	std::expected< void, JSException > defineSetter( const char* name, const JSFunc& setter ) const;
	void setOpaque( void* opaque ) const;
};

} // namespace idhan::js
