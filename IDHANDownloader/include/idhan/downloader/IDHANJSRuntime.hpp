#pragma once

#include <memory>

#include "JSReturn.hpp"
#include "quickjs.h"

class IDHANJSRuntime : public std::enable_shared_from_this< IDHANJSRuntime >
{
	struct RuntimeDeleter
	{
		void operator()( JSRuntime* ptr ) const noexcept { JS_FreeRuntime( ptr ); }
	};

	struct ContextDeleter
	{
		void operator()( JSContext* ptr ) const noexcept
		{
			if ( ptr )
			{
				JS_FreeContext( ptr );
			}
		}
	};

	// Owns memory and GC
	std::unique_ptr< JSRuntime, RuntimeDeleter > m_runtime;
	// Globals and execution
	std::unique_ptr< JSContext, ContextDeleter > m_context;

	[[nodiscard]] JSReturn checkedResult( JSValue value, const char* message );
	void defineAccessor(
		const JSReturn& object,
		const char* name,
		JSValueConst getter,
		JSValueConst setter,
		int accessor_flag );

  public:

	IDHANJSRuntime();
	[[nodiscard]] static std::shared_ptr< IDHANJSRuntime > fromContext( JSContext* context );

	[[nodiscard]] JSContext* context() const noexcept;
	[[nodiscard]] JSRuntime* runtime() const noexcept;

	[[nodiscard]] JSReturn newObject();
	[[nodiscard]] JSReturn newObject( const JSReturn& prototype );
	[[nodiscard]] JSReturn newArray();
	[[nodiscard]] JSReturn newObjectProtoClass( JSValueConst prototype, JSClassID class_id );
	void setOpaque( const JSReturn& object, void* opaque ) const;

	// These helpers borrow their inputs, return owned values, and throw on QuickJS exceptions.
	[[nodiscard]] JSReturn getProperty( const JSReturn& object, JSAtom atom );
	[[nodiscard]] JSReturn getProperty( const JSReturn& object, const char* name );
	[[nodiscard]] JSReturn getPrototype( const JSReturn& object );
	[[nodiscard]] JSReturn getClassProto( JSClassID class_id );
	// The caller owns the returned atom and must release it with JS_FreeAtom.
	[[nodiscard]] JSAtom toAtom( const JSReturn& value );
	// Returns another owned reference to the atom.
	[[nodiscard]] JSAtom duplicateAtom( JSAtom atom ) const;

	// Borrow the value and duplicate the reference consumed by QuickJS, even on failure.
	void defineProperty( const JSReturn& object, JSAtom atom, const JSReturn& value, int flags = JS_PROP_C_W_E );
	void defineProperty( const JSReturn& object, const char* name, const JSReturn& value, int flags = JS_PROP_C_W_E );
	void defineMethod( const JSReturn& object, const char* name, JSCFunction* callback, int argument_count );
	void defineTag( const JSReturn& object, JSAtom tag_atom, const char* tag );
	// Define only the supplied accessor, preserving an existing counterpart.
	void defineGetter( const JSReturn& object, const char* name, const JSReturn& getter );
	void defineSetter( const JSReturn& object, const char* name, const JSReturn& setter );
	[[nodiscard]] JSReturn call(
		const JSReturn& function,
		const JSReturn& receiver,
		int argument_count = 0,
		JSValueConst* arguments = nullptr );

	[[nodiscard]] JSReturn createIteratorPrototype( JSAtom iterator_atom );

	[[nodiscard]] bool isRegisteredClass( JSClassID class_id ) const;

	[[nodiscard]] int newClass( JSClassID class_id, const JSClassDef* definition ) const;
	void setClassProto( JSClassID class_id, const JSReturn& proto ) const;
	void setClassProto( JSClassID class_id, JSValue proto ) const;

	[[nodiscard]] JSReturn createConstructor( const char* name, JSCFunction* callback, int arg_count );

	[[nodiscard]] JSReturn createFunction( const char* name, JSCFunction* callback, int argument_count );

	[[nodiscard]] JSReturn getGlobalObject();

	void setConstructor( const JSReturn& constructor, const JSReturn& proto ) const;
};
