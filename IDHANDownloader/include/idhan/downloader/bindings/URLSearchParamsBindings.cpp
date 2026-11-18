#include "URLSearchParamsBindings.hpp"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "URL.hpp"
#include "URLSearchParams.hpp"
#include "conversions/convertFrom.hpp"
#include "conversions/convertTo.hpp"
#include "idhan/downloader/IDHANJSRuntime.hpp"
#include "idhan/downloader/JSReturn.hpp"
#include "reflect/base.hpp"
#include "reflect/callback.hpp"

namespace idhan::js
{

class ScopedJSAtom
{
	JSContext* m_context;
	JSAtom m_atom;

  public:

	ScopedJSAtom( JSContext* context, JSAtom atom ) : m_context( context ), m_atom( atom ) {}

	ScopedJSAtom( const ScopedJSAtom& ) = delete;
	ScopedJSAtom& operator=( const ScopedJSAtom& ) = delete;

	~ScopedJSAtom() { JS_FreeAtom( m_context, m_atom ); }

	JSAtom get() const { return m_atom; }

	JSAtom release() { return std::exchange( m_atom, JS_ATOM_NULL ); }
};

// Stored in a context-owned class prototype, not in a global map. This keeps
// the intrinsic iterator symbol stable if scripts replace the global Symbol.
struct SearchParamsBindingData
{
	JSRuntime* runtime;
	JSAtom iterator;

	~SearchParamsBindingData() { JS_FreeAtomRT( runtime, iterator ); }
};

enum class IteratorKind
{
	Keys,
	Values,
	Entries
};

struct SearchParamsIterator
{
	JSRuntime* runtime;
	JSValue owner;
	std::size_t position {};
	IteratorKind kind { IteratorKind::Keys };
	bool exhausted { false };

	~SearchParamsIterator() { JS_FreeValueRT( runtime, owner ); }

	void markJSValues( JSRuntime* rt, JS_MarkFunc* mark ) const { JS_MarkValue( rt, owner, mark ); }
};

class SearchParamsInputIterator
{
	JSContext* m_context;
	JSReturn m_iterator;
	JSReturn m_next;

  public:

	SearchParamsInputIterator( JSContext* ctx, JSValue iterator, JSValue next ) :
	  m_context( ctx ),
	  m_iterator( ctx, iterator ),
	  m_next( ctx, next )
	{}

	SearchParamsInputIterator( SearchParamsInputIterator&& ) = default;

	static std::expected< SearchParamsInputIterator, JSValue > open(
		JSContext* ctx,
		JSValueConst value,
		JSValueConst method )
	{
		if ( !JS_IsFunction( ctx, method ) )
		{
			return std::unexpected( JS_ThrowTypeError( ctx, "Iterator method must be callable" ) );
		}

		JSReturn iterator { ctx, JS_Call( ctx, method, value, 0, nullptr ) };

		if ( JS_IsException( iterator.m_value ) ) return std::unexpected( JS_EXCEPTION );

		if ( !JS_IsObject( iterator.m_value ) )
		{
			return std::unexpected( JS_ThrowTypeError( ctx, "Iterator must be an object" ) );
		}

		JSReturn next { ctx, JS_GetPropertyStr( ctx, iterator.m_value, "next" ) };

		if ( JS_IsException( next.m_value ) ) return std::unexpected( JS_EXCEPTION );

		if ( !JS_IsFunction( ctx, next.m_value ) )
		{
			return std::unexpected( JS_ThrowTypeError( ctx, "Iterator next must be callable" ) );
		}

		return SearchParamsInputIterator { ctx, iterator.release(), next.release() };
	}

	std::expected< std::optional< JSReturn >, JSValue > next()
	{
		JSReturn result { m_context, JS_Call( m_context, m_next.m_value, m_iterator.m_value, 0, nullptr ) };

		if ( JS_IsException( result.m_value ) ) return std::unexpected( JS_EXCEPTION );

		if ( !JS_IsObject( result.m_value ) )
		{
			return std::unexpected( JS_ThrowTypeError( m_context, "Iterator result must be an object" ) );
		}

		JSReturn done { m_context, JS_GetPropertyStr( m_context, result.m_value, "done" ) };

		if ( JS_IsException( done.m_value ) ) return std::unexpected( JS_EXCEPTION );

		if ( JS_ToBool( m_context, done.m_value ) ) return std::optional< JSReturn > {};

		JSReturn value { m_context, JS_GetPropertyStr( m_context, result.m_value, "value" ) };

		if ( JS_IsException( value.m_value ) ) return std::unexpected( JS_EXCEPTION );

		return std::optional< JSReturn > { std::move( value ) };
	}

	void closeOnFailure()
	{
		JSReturn original { m_context, JS_GetException( m_context ) };
		JSReturn method { m_context, JS_GetPropertyStr( m_context, m_iterator.m_value, "return" ) };

		if ( JS_IsException( method.m_value ) )
		{
			JS_FreeValue( m_context, JS_GetException( m_context ) );
		}
		else if ( JS_IsFunction( m_context, method.m_value ) )
		{
			JSReturn result { m_context, JS_Call( m_context, method.m_value, m_iterator.m_value, 0, nullptr ) };

			if ( JS_IsException( result.m_value ) ) JS_FreeValue( m_context, JS_GetException( m_context ) );
		}

		JS_Throw( m_context, original.release() );
	}
};

std::expected< std::vector< std::string >, JSValue > readSearchParamsPair(
	JSContext* ctx,
	JSValueConst value,
	JSAtom iterator_atom )
{
	if ( !JS_IsObject( value ) )
	{
		return std::unexpected( JS_ThrowTypeError( ctx, "URLSearchParams entries must be iterable objects" ) );
	}

	JSReturn method { ctx, JS_GetProperty( ctx, value, iterator_atom ) };

	if ( JS_IsException( method.m_value ) ) return std::unexpected( JS_EXCEPTION );

	auto iterator_e { SearchParamsInputIterator::open( ctx, value, method.m_value ) };

	if ( !iterator_e.has_value() ) return std::unexpected( JS_EXCEPTION );

	auto& iterator { iterator_e.value() };
	std::vector< std::string > result;

	for ( ;; )
	{
		auto step_e { iterator.next() };

		if ( !step_e.has_value() ) return std::unexpected( JS_EXCEPTION );

		auto& step { step_e.value() };

		if ( !step.has_value() ) return result;

		auto text_e { convertTo< std::string >( ctx, step.value().m_value ) };

		if ( !text_e.has_value() )
		{
			iterator.closeOnFailure();
			return std::unexpected( JS_EXCEPTION );
		}

		result.push_back( std::move( text_e.value() ) );
	}
}

std::expected< ada::url_search_params, JSValue > readSearchParamsSequence(
	JSContext* ctx,
	JSValueConst value,
	JSValueConst method,
	JSAtom iterator_atom )
{
	auto iterator_e { SearchParamsInputIterator::open( ctx, value, method ) };

	if ( !iterator_e.has_value() ) return std::unexpected( JS_EXCEPTION );

	auto& iterator { iterator_e.value() };
	std::vector< std::vector< std::string > > pairs;

	for ( ;; )
	{
		auto step_e { iterator.next() };

		if ( !step_e.has_value() ) return std::unexpected( JS_EXCEPTION );

		auto& step { step_e.value() };

		if ( !step.has_value() ) break;

		auto pair_e { readSearchParamsPair( ctx, step.value().m_value, iterator_atom ) };

		if ( !pair_e.has_value() )
		{
			iterator.closeOnFailure();
			return std::unexpected( JS_EXCEPTION );
		}

		pairs.push_back( std::move( pair_e.value() ) );
	}

	ada::url_search_params result;

	// Web IDL converts the entire sequence before URLSearchParams validates pair lengths.
	for ( const auto& pair : pairs )
	{
		if ( pair.size() != 2 )
		{
			return std::unexpected( JS_ThrowTypeError( ctx, "URLSearchParams entries must contain two values" ) );
		}

		result.append( pair[ 0 ], pair[ 1 ] );
	}

	return result;
}

struct SearchParamsOwnKeys
{
	JSContext* context;
	JSPropertyEnum* properties {};
	std::uint32_t count {};

	~SearchParamsOwnKeys() { JS_FreePropertyEnum( context, properties, count ); }
};

std::expected< ada::url_search_params, JSValue > readSearchParamsRecord( JSContext* ctx, JSValueConst value )
{
	SearchParamsOwnKeys keys { .context = ctx };

	if ( JS_GetOwnPropertyNames( ctx, &keys.properties, &keys.count, value, JS_GPN_STRING_MASK | JS_GPN_SYMBOL_MASK )
	     < 0 )
	{
		return std::unexpected( JS_EXCEPTION );
	}

	ada::url_search_params result;

	for ( std::uint32_t index {}; index < keys.count; ++index )
	{
		const auto atom { keys.properties[ index ].atom };
		JSPropertyDescriptor descriptor {};
		const auto exists { JS_GetOwnProperty( ctx, &descriptor, value, atom ) };

		if ( exists < 0 ) return std::unexpected( JS_EXCEPTION );

		if ( exists == 0 ) continue;

		const bool enumerable { ( descriptor.flags & JS_PROP_ENUMERABLE ) != 0 };
		JS_FreeValue( ctx, descriptor.value );
		JS_FreeValue( ctx, descriptor.getter );
		JS_FreeValue( ctx, descriptor.setter );

		if ( !enumerable ) continue;

		JSReturn key { ctx, JS_AtomToValue( ctx, atom ) };

		if ( JS_IsException( key.m_value ) ) return std::unexpected( JS_EXCEPTION );

		auto name_e { convertTo< std::string >( ctx, key.m_value ) };

		if ( !name_e.has_value() ) return std::unexpected( JS_EXCEPTION );

		JSReturn entry { ctx, JS_GetProperty( ctx, value, atom ) };

		if ( JS_IsException( entry.m_value ) ) return std::unexpected( JS_EXCEPTION );

		auto text_e { convertTo< std::string >( ctx, entry.m_value ) };

		if ( !text_e.has_value() ) return std::unexpected( JS_EXCEPTION );

		result.set( name_e.value(), text_e.value() );
	}

	return result;
}

JSValue constructSearchParams( JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* args )
{
	auto instance { std::make_unique< URLSearchParams >() };

	if ( argc > 0 && !JS_IsUndefined( args[ 0 ] ) )
	{
		if ( JS_IsObject( args[ 0 ] ) )
		{
			JSReturn binding { ctx, JS_GetClassProto( ctx, BindingClassID< SearchParamsBindingData >::class_id ) };

			if ( JS_IsException( binding.m_value ) ) return JS_EXCEPTION;

			const auto* data { static_cast< const SearchParamsBindingData* >(
				JS_GetOpaque2( ctx, binding.m_value, BindingClassID< SearchParamsBindingData >::class_id ) ) };

			if ( data == nullptr ) return JS_EXCEPTION;

			JSReturn method { ctx, JS_GetProperty( ctx, args[ 0 ], data->iterator ) };

			if ( JS_IsException( method.m_value ) ) return JS_EXCEPTION;

			auto params_e { JS_IsUndefined( method.m_value ) || JS_IsNull( method.m_value ) ?
			                    readSearchParamsRecord( ctx, args[ 0 ] ) :
			                    readSearchParamsSequence( ctx, args[ 0 ], method.m_value, data->iterator ) };

			if ( !params_e.has_value() ) return JS_EXCEPTION;

			instance->list() = std::move( params_e.value() );
		}
		else
		{
			auto text_e { convertTo< std::string >( ctx, args[ 0 ] ) };

			if ( !text_e.has_value() ) return JS_EXCEPTION;

			instance->list() = ada::url_search_params { text_e.value() };
		}
	}

	JSReturn prototype { ctx, JS_GetPropertyStr( ctx, new_target, "prototype" ) };

	if ( JS_IsException( prototype.m_value ) ) return JS_EXCEPTION;

	JSReturn object {
		ctx, JS_NewObjectProtoClass( ctx, prototype.m_value, BindingClassID< URLSearchParams >::class_id )
	};

	if ( JS_IsException( object.m_value ) ) return JS_EXCEPTION;

	JS_SetOpaque( object.m_value, instance.release() );
	return object.release();
}

JSValue searchParamsForEach( JSContext* ctx, JSValueConst value, int argc, JSValueConst* args )
{
	auto* params {
		static_cast< URLSearchParams* >( JS_GetOpaque2( ctx, value, BindingClassID< URLSearchParams >::class_id ) )
	};

	if ( params == nullptr ) return JS_EXCEPTION;

	if ( argc < 1 || !JS_IsFunction( ctx, args[ 0 ] ) ) return JS_ThrowTypeError( ctx, "forEach requires a callback" );

	const JSValueConst receiver { argc > 1 ? args[ 1 ] : JS_UNDEFINED };

	for ( std::size_t index {}; index < params->size(); ++index )
	{
		const auto pair { params->list()[ index ] };
		JSReturn name { ctx, JS_NewStringLen( ctx, pair.first.data(), pair.first.size() ) };

		if ( JS_IsException( name.m_value ) ) return JS_EXCEPTION;

		JSReturn text { ctx, JS_NewStringLen( ctx, pair.second.data(), pair.second.size() ) };

		if ( JS_IsException( text.m_value ) ) return JS_EXCEPTION;

		JSValue arguments[] { text.m_value, name.m_value, value };
		JSReturn result { ctx, JS_Call( ctx, args[ 0 ], receiver, 3, arguments ) };

		if ( JS_IsException( result.m_value ) ) return JS_EXCEPTION;
	}

	return JS_UNDEFINED;
}

template < IteratorKind kind >
JSValue createSearchParamsIterator( JSContext* ctx, JSValueConst value, int, JSValueConst* )
{
	if ( JS_GetOpaque2( ctx, value, BindingClassID< URLSearchParams >::class_id ) == nullptr ) return JS_EXCEPTION;

	JSReturn object { ctx, JS_NewObjectClass( ctx, BindingClassID< SearchParamsIterator >::class_id ) };

	if ( JS_IsException( object.m_value ) ) return JS_EXCEPTION;

	auto iterator { std::make_unique< SearchParamsIterator >() };
	iterator->runtime = JS_GetRuntime( ctx );
	iterator->owner = JS_DupValue( ctx, value );
	iterator->kind = kind;
	JS_SetOpaque( object.m_value, iterator.release() );
	return object.release();
}

JSValue nextSearchParamsIterator( JSContext* ctx, JSValueConst value, int, JSValueConst* )
{
	auto* iterator { static_cast< SearchParamsIterator* >(
		JS_GetOpaque2( ctx, value, BindingClassID< SearchParamsIterator >::class_id ) ) };

	if ( iterator == nullptr ) return JS_EXCEPTION;

	auto* params { static_cast< URLSearchParams* >(
		JS_GetOpaque2( ctx, iterator->owner, BindingClassID< URLSearchParams >::class_id ) ) };

	if ( params == nullptr ) return JS_EXCEPTION;

	const bool done { iterator->exhausted || iterator->position >= params->size() };
	iterator->exhausted = done;
	JSReturn result { ctx, JS_NewObject( ctx ) };

	if ( JS_IsException( result.m_value ) ) return JS_EXCEPTION;

	if ( JS_SetPropertyStr( ctx, result.m_value, "done", JS_NewBool( ctx, done ) ) < 0 ) return JS_EXCEPTION;

	if ( done )
	{
		if ( JS_SetPropertyStr( ctx, result.m_value, "value", JS_UNDEFINED ) < 0 ) return JS_EXCEPTION;

		return result.release();
	}

	const auto pair { params->list()[ iterator->position++ ] };
	JSReturn name { ctx, JS_NewStringLen( ctx, pair.first.data(), pair.first.size() ) };

	if ( JS_IsException( name.m_value ) ) return JS_EXCEPTION;

	JSReturn text { ctx, JS_NewStringLen( ctx, pair.second.data(), pair.second.size() ) };

	if ( JS_IsException( text.m_value ) ) return JS_EXCEPTION;

	if ( iterator->kind == IteratorKind::Keys )
	{
		if ( JS_SetPropertyStr( ctx, result.m_value, "value", name.release() ) < 0 ) return JS_EXCEPTION;
	}
	else if ( iterator->kind == IteratorKind::Values )
	{
		if ( JS_SetPropertyStr( ctx, result.m_value, "value", text.release() ) < 0 ) return JS_EXCEPTION;
	}
	else
	{
		JSReturn entry { ctx, JS_NewArray( ctx ) };

		if ( JS_IsException( entry.m_value ) ) return JS_EXCEPTION;

		if ( JS_SetPropertyUint32( ctx, entry.m_value, 0, name.release() ) < 0 ) return JS_EXCEPTION;

		if ( JS_SetPropertyUint32( ctx, entry.m_value, 1, text.release() ) < 0 ) return JS_EXCEPTION;

		if ( JS_SetPropertyStr( ctx, result.m_value, "value", entry.release() ) < 0 ) return JS_EXCEPTION;
	}

	return result.release();
}

JSValue getURLSearchParams( JSContext* ctx, JSValueConst value, int, JSValueConst* )
{
	auto* url { static_cast< URL* >( JS_GetOpaque2( ctx, value, BindingClassID< URL >::class_id ) ) };

	if ( url == nullptr ) return JS_EXCEPTION;

	return url->searchParams( ctx );
}

void defineURLMethod(
	const std::shared_ptr< IDHANJSRuntime >& runtime,
	JSValueConst object,
	const char* name,
	JSCFunction* callback,
	int length )
{
	auto* ctx { runtime->context() };
	JSReturn function { runtime->createFunction( name, callback, length ) };

	if ( JS_DefinePropertyValueStr(
			 ctx, object, name, function.release(), JS_PROP_WRITABLE | JS_PROP_ENUMERABLE | JS_PROP_CONFIGURABLE )
	     < 0 )
	{
		throw std::runtime_error( "Unable to install URL method" );
	}
}

void defineURLTag( JSContext* ctx, JSValueConst object, JSAtom atom, const char* tag )
{
	JSReturn text { ctx, JS_NewString( ctx, tag ) };

	if ( JS_IsException( text.m_value ) ) throw std::runtime_error( "Unable to create URL type tag" );

	if ( JS_DefinePropertyValue( ctx, object, atom, text.release(), JS_PROP_CONFIGURABLE ) < 0 )
	{
		throw std::runtime_error( "Unable to install URL type tag" );
	}
}

void installURLSearchParamsBindings( const std::shared_ptr< IDHANJSRuntime >& runtime )
{
	auto* ctx { runtime->context() };
	installBindingsFor< URLSearchParams >( runtime );
	registerBindingClass< SearchParamsBindingData >( runtime, "URLBindingData" );
	registerBindingClass< SearchParamsIterator >( runtime, "URLSearchParams Iterator" );

	JSReturn global { runtime->getGlobalObject() };
	JSReturn symbol { ctx, JS_GetPropertyStr( ctx, global.m_value, "Symbol" ) };

	if ( JS_IsException( symbol.m_value ) ) throw std::runtime_error( "Unable to load Symbol" );

	JSReturn iterator_symbol { ctx, JS_GetPropertyStr( ctx, symbol.m_value, "iterator" ) };
	JSReturn tag_symbol { ctx, JS_GetPropertyStr( ctx, symbol.m_value, "toStringTag" ) };

	if ( JS_IsException( iterator_symbol.m_value ) || JS_IsException( tag_symbol.m_value ) )
	{
		throw std::runtime_error( "Unable to load URL symbols" );
	}

	ScopedJSAtom iterator_atom { ctx, JS_ValueToAtom( ctx, iterator_symbol.m_value ) };
	ScopedJSAtom tag_atom { ctx, JS_ValueToAtom( ctx, tag_symbol.m_value ) };

	if ( iterator_atom.get() == JS_ATOM_NULL || tag_atom.get() == JS_ATOM_NULL )
	{
		throw std::runtime_error( "Unable to create URL symbol atoms" );
	}

	JSReturn binding {
		ctx, JS_NewObjectProtoClass( ctx, JS_NULL, BindingClassID< SearchParamsBindingData >::class_id )
	};

	if ( JS_IsException( binding.m_value ) ) throw std::runtime_error( "Unable to create URL binding data" );

	auto data { std::make_unique< SearchParamsBindingData >() };
	data->runtime = JS_GetRuntime( ctx );
	data->iterator = JS_DupAtom( ctx, iterator_atom.get() );
	JS_SetOpaque( binding.m_value, data.release() );
	JS_SetClassProto( ctx, BindingClassID< SearchParamsBindingData >::class_id, binding.release() );

	JSReturn prototype { runtime, JS_GetClassProto( ctx, BindingClassID< URLSearchParams >::class_id ) };
	JSReturn constructor {
		runtime->createConstructor( "URLSearchParams", checkedBindingCallback< constructSearchParams >, 0 )
	};

	if ( runtime->setConstructor( constructor, prototype ) < 0 )
		throw std::runtime_error( "Unable to link URLSearchParams constructor" );

	if ( JS_SetPropertyStr( ctx, global.m_value, "URLSearchParams", constructor.dupValue() ) < 0 )
	{
		throw std::runtime_error( "Unable to expose URLSearchParams" );
	}

	defineURLMethod( runtime, prototype.m_value, "forEach", checkedBindingCallback< searchParamsForEach >, 1 );
	defineURLMethod(
		runtime,
		prototype.m_value,
		"keys",
		checkedBindingCallback< createSearchParamsIterator< IteratorKind::Keys > >,
		0 );
	defineURLMethod(
		runtime,
		prototype.m_value,
		"values",
		checkedBindingCallback< createSearchParamsIterator< IteratorKind::Values > >,
		0 );
	defineURLMethod(
		runtime,
		prototype.m_value,
		"entries",
		checkedBindingCallback< createSearchParamsIterator< IteratorKind::Entries > >,
		0 );
	JSReturn entries { ctx, JS_GetPropertyStr( ctx, prototype.m_value, "entries" ) };

	if ( JS_IsException( entries.m_value ) ) throw std::runtime_error( "Unable to load entries method" );

	if ( JS_DefinePropertyValue(
			 ctx, prototype.m_value, iterator_atom.get(), entries.release(), JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE )
	     < 0 )
	{
		throw std::runtime_error( "Unable to install URLSearchParams iterator" );
	}

	defineURLTag( ctx, prototype.m_value, tag_atom.get(), "URLSearchParams" );

	JSReturn array { ctx, JS_NewArray( ctx ) };

	if ( JS_IsException( array.m_value ) ) throw std::runtime_error( "Unable to create iterator prototype source" );

	JSReturn array_iterator_method { ctx, JS_GetProperty( ctx, array.m_value, iterator_atom.get() ) };

	if ( JS_IsException( array_iterator_method.m_value ) ) throw std::runtime_error( "Unable to load array iterator" );

	JSReturn array_iterator { ctx, JS_Call( ctx, array_iterator_method.m_value, array.m_value, 0, nullptr ) };

	if ( JS_IsException( array_iterator.m_value ) ) throw std::runtime_error( "Unable to create array iterator" );

	JSReturn array_iterator_prototype { ctx, JS_GetPrototype( ctx, array_iterator.m_value ) };

	if ( JS_IsException( array_iterator_prototype.m_value ) )
		throw std::runtime_error( "Unable to load array iterator prototype" );

	JSReturn iterator_prototype { ctx, JS_GetPrototype( ctx, array_iterator_prototype.m_value ) };

	if ( JS_IsException( iterator_prototype.m_value ) ) throw std::runtime_error( "Unable to load iterator prototype" );

	JSReturn prototype_object { ctx, JS_NewObjectProto( ctx, iterator_prototype.m_value ) };

	if ( JS_IsException( prototype_object.m_value ) )
		throw std::runtime_error( "Unable to create URL iterator prototype" );

	defineURLMethod( runtime, prototype_object.m_value, "next", checkedBindingCallback< nextSearchParamsIterator >, 0 );
	defineURLTag( ctx, prototype_object.m_value, tag_atom.get(), "URLSearchParams Iterator" );
	JS_SetClassProto( ctx, BindingClassID< SearchParamsIterator >::class_id, prototype_object.release() );

	JSReturn url_prototype { ctx, JS_GetClassProto( ctx, BindingClassID< URL >::class_id ) };

	if ( JS_IsException( url_prototype.m_value ) ) throw std::runtime_error( "Unable to load URL prototype" );

	defineURLTag( ctx, url_prototype.m_value, tag_atom.get(), "URL" );
	ScopedJSAtom search_params_atom { ctx, JS_NewAtom( ctx, "searchParams" ) };

	if ( search_params_atom.get() == JS_ATOM_NULL ) throw std::runtime_error( "Unable to create searchParams atom" );

	JSReturn getter { runtime->createFunction( "get searchParams", checkedBindingCallback< getURLSearchParams >, 0 ) };

	if ( JS_DefineProperty(
			 ctx,
			 url_prototype.m_value,
			 search_params_atom.get(),
			 JS_UNDEFINED,
			 getter.m_value,
			 JS_UNDEFINED,
			 JS_PROP_HAS_GET | JS_PROP_HAS_ENUMERABLE | JS_PROP_ENUMERABLE | JS_PROP_HAS_CONFIGURABLE
	             | JS_PROP_CONFIGURABLE )
	     <= 0 )
	{
		throw std::runtime_error( "Unable to install searchParams getter" );
	}
}

} // namespace idhan::js

JSValue URL::searchParams( JSContext* context )
{
	if ( JS_IsUndefined( m_search_params ) )
	{
		JSValue object { idhan::js::wrapNativeObject( context, URLSearchParams::linked( m_state ) ) };

		if ( JS_IsException( object ) ) return JS_EXCEPTION;

		m_cache_runtime = JS_GetRuntime( context );
		m_search_params = object;
	}

	return JS_DupValue( context, m_search_params );
}
