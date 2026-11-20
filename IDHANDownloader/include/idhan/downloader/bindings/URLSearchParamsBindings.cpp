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
#include "conversions/convertFromJS.hpp"
#include "conversions/convertFromNative.hpp"
#include "idhan/downloader/IDHANJSRuntime.hpp"
#include "idhan/downloader/JSFunc.hpp"
#include "idhan/downloader/JSReturn.hpp"
#include "reflect/BindingHandle.hpp"
#include "reflect/callback.hpp"
#include "reflect/install.hpp"
#include "reflect/iterator.hpp"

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

	[[nodiscard]] JSAtom get() const { return m_atom; }

	JSAtom release() { return std::exchange( m_atom, JS_ATOM_NULL ); }
};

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
	JSReturn owner;
	std::size_t position {};
	IteratorKind kind { IteratorKind::Keys };
	bool exhausted { false };

	void markJSValues( JSRuntime* rt, JS_MarkFunc* mark ) const { JS_MarkValue( rt, owner.m_value, mark ); }

	[[= RawMethod( "next", 0 )]] static JSValue next(
		JSContext* ctx,
		JSValueConst value,
		int argc,
		JSValueConst* args );
};

class SearchParamsInputIterator
{
	JSMethod m_next;

	explicit SearchParamsInputIterator( JSMethod next ) : m_next( std::move( next ) ) {}

  public:

	SearchParamsInputIterator( SearchParamsInputIterator&& ) = default;

	static std::expected< SearchParamsInputIterator, JSReturn > open( const JSMethod& method )
	{
		const auto runtime { method.m_this_handle.runtime() };
		JSReturn iterator { method.call() };

		if ( iterator.isException() ) return std::unexpected( runtime->propogateException() );

		if ( !iterator.isObject() )
		{
			return std::unexpected( runtime->createTypeError( "Iterator must be an object" ) );
		}

		JSReturn next { runtime->wrap( JS_GetPropertyStr( runtime->context(), iterator.m_value, "next" ) ) };

		if ( next.isException() ) return std::unexpected( runtime->propogateException() );

		if ( !next.isFunction() )
		{
			return std::unexpected( runtime->createTypeError( "Iterator next must be callable" ) );
		}

		return SearchParamsInputIterator { JSMethod { std::move( iterator ), std::move( next ) } };
	}

	std::expected< std::optional< JSReturn >, JSReturn > next()
	{
		const auto runtime { m_next.m_handle.runtime() };
		JSReturn result { m_next.call() };

		if ( result.isException() ) return std::unexpected( runtime->propogateException() );

		if ( !result.isObject() )
		{
			return std::unexpected( runtime->createTypeError( "Iterator result must be an object" ) );
		}

		JSReturn done { runtime->wrap( JS_GetPropertyStr( runtime->context(), result.m_value, "done" ) ) };

		if ( done.isException() ) return std::unexpected( runtime->propogateException() );

		if ( done.toBool() ) return std::optional< JSReturn > {};

		JSReturn value { runtime->wrap( JS_GetPropertyStr( runtime->context(), result.m_value, "value" ) ) };

		if ( value.isException() ) return std::unexpected( runtime->propogateException() );

		return std::optional< JSReturn > { std::move( value ) };
	}

	void closeOnFailure()
	{
		const auto runtime { m_next.m_handle.runtime() };
		JSReturn original { runtime->getException() };
		JSReturn method {
			runtime->wrap( JS_GetPropertyStr( runtime->context(), m_next.m_this_handle.m_value, "return" ) )
		};

		if ( method.isException() )
		{
			const JSReturn ignored { runtime->getException() };
		}
		else if ( method.isFunction() )
		{
			const JSMethod return_method { runtime->wrap( m_next.m_this_handle.dupValue() ), std::move( method ) };
			JSReturn result { return_method.call() };

			if ( result.isException() )
			{
				const JSReturn ignored { runtime->getException() };
			}
		}

		runtime->throwException( std::move( original ) );
	}
};

std::expected< std::vector< std::string >, JSReturn > readSearchParamsPair( JSReturn value, JSAtom iterator_atom )
{
	const auto runtime { value.runtime() };

	if ( !value.isObject() )
	{
		return std::unexpected( runtime->createTypeError( "URLSearchParams entries must be iterable objects" ) );
	}

	JSReturn method { runtime->wrap( JS_GetProperty( runtime->context(), value.m_value, iterator_atom ) ) };

	if ( method.isException() ) return std::unexpected( runtime->propogateException() );

	if ( !method.isFunction() )
	{
		return std::unexpected( runtime->createTypeError( "Iterator method must be callable" ) );
	}

	auto iterator_e { SearchParamsInputIterator::open( JSMethod { std::move( value ), std::move( method ) } ) };

	if ( !iterator_e.has_value() ) return std::unexpected( std::move( iterator_e.error() ) );

	auto& iterator { *iterator_e };
	std::vector< std::string > result;

	while ( true )
	{
		auto step_e { iterator.next() };

		if ( !step_e.has_value() ) return std::unexpected( std::move( step_e.error() ) );

		auto& step { *step_e };

		if ( !step.has_value() ) return result;

		auto text_e { convertFromJS< std::string >( runtime->context(), step.value().m_value ) };

		if ( !text_e.has_value() )
		{
			iterator.closeOnFailure();
			return std::unexpected( runtime->propogateException() );
		}

		result.push_back( std::move( text_e.value() ) );
	}
}

std::expected< ada::url_search_params, JSReturn > readSearchParamsSequence(
	const JSMethod& iterator_method,
	JSAtom iterator_atom )
{
	const auto runtime { iterator_method.m_handle.runtime() };
	auto iterator_e { SearchParamsInputIterator::open( iterator_method ) };

	if ( !iterator_e.has_value() ) return std::unexpected( std::move( iterator_e.error() ) );

	auto& iterator { *iterator_e };
	std::vector< std::vector< std::string > > pairs;

	while ( true )
	{
		auto step_e { iterator.next() };

		if ( !step_e.has_value() ) return std::unexpected( std::move( step_e.error() ) );

		auto& step { *step_e };

		if ( !step.has_value() ) break;

		auto pair_e { readSearchParamsPair( std::move( step.value() ), iterator_atom ) };

		if ( !pair_e.has_value() )
		{
			iterator.closeOnFailure();
			return std::unexpected( runtime->propogateException() );
		}

		pairs.push_back( std::move( *pair_e ) );
	}

	ada::url_search_params result;

	// Web IDL converts the entire sequence before URLSearchParams validates pair lengths.
	for ( const auto& pair : pairs )
	{
		if ( pair.size() != 2 )
		{
			return std::unexpected( runtime->createTypeError( "URLSearchParams entries must contain two values" ) );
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

std::expected< ada::url_search_params, JSReturn > readSearchParamsRecord( const JSReturn& value )
{
	const auto runtime { value.runtime() };
	JSContext* ctx { runtime->context() };
	SearchParamsOwnKeys keys { .context = ctx };
	const int key_flags { JS_GPN_STRING_MASK | JS_GPN_SYMBOL_MASK };
	const int key_status { JS_GetOwnPropertyNames( ctx, &keys.properties, &keys.count, value.m_value, key_flags ) };

	if ( key_status < 0 ) return std::unexpected( runtime->propogateException() );

	ada::url_search_params result;

	for ( std::uint32_t index {}; index < keys.count; ++index )
	{
		const auto atom { keys.properties[ index ].atom };
		JSPropertyDescriptor descriptor {};
		const auto exists { JS_GetOwnProperty( ctx, &descriptor, value.m_value, atom ) };

		if ( exists < 0 ) return std::unexpected( runtime->propogateException() );

		if ( exists == 0 ) continue;

		const JSReturn descriptor_value { runtime->wrap( descriptor.value ) };
		const JSReturn descriptor_getter { runtime->wrap( descriptor.getter ) };
		const JSReturn descriptor_setter { runtime->wrap( descriptor.setter ) };
		const bool enumerable { ( descriptor.flags & JS_PROP_ENUMERABLE ) != 0 };

		if ( !enumerable ) continue;

		JSReturn key { runtime->wrap( JS_AtomToValue( ctx, atom ) ) };

		if ( key.isException() ) return std::unexpected( runtime->propogateException() );

		auto name_e { convertFromJS< std::string >( ctx, key.m_value ) };

		if ( !name_e.has_value() ) return std::unexpected( runtime->propogateException() );

		JSReturn entry { runtime->wrap( JS_GetProperty( ctx, value.m_value, atom ) ) };

		if ( entry.isException() ) return std::unexpected( runtime->propogateException() );

		auto text_e { convertFromJS< std::string >( ctx, entry.m_value ) };

		if ( !text_e.has_value() ) return std::unexpected( runtime->propogateException() );

		result.set( name_e.value(), text_e.value() );
	}

	return result;
}

JSValue constructSearchParams( JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* args )
{
	const auto runtime { IDHANJSRuntime::fromContext( ctx ) };
	auto instance { std::make_unique< URLSearchParams >() };
	const bool has_init { argc > 0 && !JS_IsUndefined( args[ 0 ] ) };

	if ( has_init )
	{
		JSReturn init { runtime->wrap( JS_DupValue( ctx, args[ 0 ] ) ) };

		if ( init.isObject() )
		{
			const auto class_id { BindingClassID< SearchParamsBindingData >::class_id.load() };
			JSReturn binding { runtime->wrap( JS_GetClassProto( ctx, class_id ) ) };

			if ( binding.isException() ) return JS_EXCEPTION;

			const auto* data { bindingInstance< SearchParamsBindingData >( ctx, binding.m_value ) };

			if ( data == nullptr ) return JS_EXCEPTION;

			JSReturn method { runtime->wrap( JS_GetProperty( ctx, init.m_value, data->iterator ) ) };

			if ( method.isException() ) return JS_EXCEPTION;

			const bool is_record { method.isUndefined() || method.isNull() };

			if ( is_record )
			{
				auto params_e { readSearchParamsRecord( init ) };

				if ( !params_e.has_value() ) return JS_EXCEPTION;

				instance->list() = std::move( *params_e );
			}
			else
			{
				if ( !method.isFunction() ) return JS_ThrowTypeError( ctx, "Iterator method must be callable" );

				const JSMethod iterator_method { std::move( init ), std::move( method ) };
				auto params_e { readSearchParamsSequence( iterator_method, data->iterator ) };

				if ( !params_e.has_value() ) return JS_EXCEPTION;

				instance->list() = std::move( *params_e );
			}
		}
		else
		{
			auto text_e { convertFromJS< std::string >( ctx, init.m_value ) };

			if ( !text_e.has_value() ) return JS_EXCEPTION;

			instance->list() = ada::url_search_params { text_e.value() };
		}
	}

	JSReturn prototype { runtime->wrap( JS_GetPropertyStr( ctx, new_target, "prototype" ) ) };

	if ( prototype.isException() ) return JS_EXCEPTION;

	std::shared_ptr< URLSearchParams > params { std::move( instance ) };

	return wrapNativeObject< URLSearchParams >( ctx, std::move( params ), prototype.m_value );
}

struct SearchParamsMethods
{
	[[= RawMethod( "forEach", 1 )]] static JSValue forEach(
		JSContext* ctx,
		JSValueConst value,
		int argc,
		JSValueConst* args );

	[[= RawMethod( "keys", 0 )]] static JSValue keys(
		JSContext* ctx,
		JSValueConst value,
		int argc,
		JSValueConst* args );

	[[= RawMethod( "values", 0 )]] static JSValue values(
		JSContext* ctx,
		JSValueConst value,
		int argc,
		JSValueConst* args );

	[[= RawMethod( "entries", 0 )]] static JSValue entries(
		JSContext* ctx,
		JSValueConst value,
		int argc,
		JSValueConst* args );
};

JSValue SearchParamsMethods::forEach( JSContext* ctx, JSValueConst value, int argc, JSValueConst* args )
{
	auto* params { bindingInstance< URLSearchParams >( ctx, value ) };

	if ( params == nullptr ) return JS_EXCEPTION;

	if ( argc < 1 ) return JS_ThrowTypeError( ctx, "forEach requires a callback" );

	if ( !JS_IsFunction( ctx, args[ 0 ] ) ) return JS_ThrowTypeError( ctx, "forEach requires a callback" );

	const auto runtime { IDHANJSRuntime::fromContext( ctx ) };
	const JSValueConst receiver { argc > 1 ? args[ 1 ] : JS_UNDEFINED };
	const JSMethod callback {
		runtime->wrap( JS_DupValue( ctx, receiver ) ), runtime->wrap( JS_DupValue( ctx, args[ 0 ] ) )
	};

	for ( std::size_t index {}; index < params->size(); ++index )
	{
		const auto pair { params->list()[ index ] };
		JSReturn name { runtime->wrap( JS_NewStringLen( ctx, pair.first.data(), pair.first.size() ) ) };

		if ( name.isException() ) return JS_EXCEPTION;

		JSReturn text { runtime->wrap( JS_NewStringLen( ctx, pair.second.data(), pair.second.size() ) ) };

		if ( text.isException() ) return JS_EXCEPTION;

		JSValue arguments[] { text.m_value, name.m_value, value };
		JSReturn result { callback.call( 3, arguments ) };

		if ( result.isException() ) return JS_EXCEPTION;
	}

	return JS_UNDEFINED;
}

template < IteratorKind kind >
JSValue createSearchParamsIterator( JSContext* ctx, JSValueConst value, int, JSValueConst* )
{
	if ( bindingInstance< URLSearchParams >( ctx, value ) == nullptr ) return JS_EXCEPTION;

	const auto runtime { IDHANJSRuntime::fromContext( ctx ) };
	auto iterator { std::make_shared< SearchParamsIterator >() };
	iterator->owner = runtime->wrap( JS_DupValue( ctx, value ) );
	iterator->kind = kind;

	return wrapNativeObject< SearchParamsIterator >( ctx, std::move( iterator ) );
}

JSValue SearchParamsMethods::keys( JSContext* ctx, JSValueConst value, int argc, JSValueConst* args )
{
	return createSearchParamsIterator< IteratorKind::Keys >( ctx, value, argc, args );
}

JSValue SearchParamsMethods::values( JSContext* ctx, JSValueConst value, int argc, JSValueConst* args )
{
	return createSearchParamsIterator< IteratorKind::Values >( ctx, value, argc, args );
}

JSValue SearchParamsMethods::entries( JSContext* ctx, JSValueConst value, int argc, JSValueConst* args )
{
	return createSearchParamsIterator< IteratorKind::Entries >( ctx, value, argc, args );
}

JSValue SearchParamsIterator::next( JSContext* ctx, JSValueConst value, int, JSValueConst* )
{
	auto* iterator { bindingInstance< SearchParamsIterator >( ctx, value ) };

	if ( iterator == nullptr ) return JS_EXCEPTION;

	auto* params { bindingInstance< URLSearchParams >( ctx, iterator->owner.m_value ) };

	if ( params == nullptr ) return JS_EXCEPTION;

	const auto runtime { IDHANJSRuntime::fromContext( ctx ) };
	const bool done { iterator->exhausted || iterator->position >= params->size() };
	iterator->exhausted = done;
	JSReturn result { runtime->wrap( JS_NewObject( ctx ) ) };

	if ( result.isException() ) return JS_EXCEPTION;

	if ( JS_SetPropertyStr( ctx, result.m_value, "done", JS_NewBool( ctx, done ) ) < 0 ) return JS_EXCEPTION;

	if ( done )
	{
		if ( JS_SetPropertyStr( ctx, result.m_value, "value", JS_UNDEFINED ) < 0 ) return JS_EXCEPTION;

		return result.release();
	}

	const auto pair { params->list()[ iterator->position++ ] };
	JSReturn name { runtime->wrap( JS_NewStringLen( ctx, pair.first.data(), pair.first.size() ) ) };

	if ( name.isException() ) return JS_EXCEPTION;

	JSReturn text { runtime->wrap( JS_NewStringLen( ctx, pair.second.data(), pair.second.size() ) ) };

	if ( text.isException() ) return JS_EXCEPTION;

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
		JSReturn entry { runtime->wrap( JS_NewArray( ctx ) ) };

		if ( entry.isException() ) return JS_EXCEPTION;

		if ( JS_SetPropertyUint32( ctx, entry.m_value, 0, name.release() ) < 0 ) return JS_EXCEPTION;

		if ( JS_SetPropertyUint32( ctx, entry.m_value, 1, text.release() ) < 0 ) return JS_EXCEPTION;

		if ( JS_SetPropertyStr( ctx, result.m_value, "value", entry.release() ) < 0 ) return JS_EXCEPTION;
	}

	return result.release();
}

void installURLSearchParamsBindings( const std::shared_ptr< IDHANJSRuntime >& runtime )
{
	installClassBindings< URLSearchParams >( runtime, checkedBindingCallback< constructSearchParams >, 0 );
	const auto binding_class { registerBindingClass< SearchParamsBindingData >( runtime, "URLBindingData" ) };

	auto global { runtime->getGlobalObject() };
	auto symbol { runtime->getProperty( global, "Symbol" ) };
	auto iterator_symbol { runtime->getProperty( symbol, "iterator" ) };
	auto tag_symbol { runtime->getProperty( symbol, "toStringTag" ) };

	ScopedJSAtom iterator_atom { runtime->context(), runtime->toAtom( iterator_symbol ) };
	ScopedJSAtom tag_atom { runtime->context(), runtime->toAtom( tag_symbol ) };

	auto binding { runtime->newObjectProtoClass( JS_NULL, binding_class ) };
	auto data { std::make_shared< SearchParamsBindingData >() };
	data->runtime = runtime->runtime();
	data->iterator = runtime->duplicateAtom( iterator_atom.get() );
	auto handle { std::make_unique< BindingHandle< SearchParamsBindingData > >( std::move( data ) ) };
	runtime->setOpaque( binding, handle.release() );
	runtime->setClassProto( binding_class, binding );

	auto prototype { runtime->getClassProto( BindingClassID< URLSearchParams >::class_id ) };
	installPrototypeBindings< SearchParamsMethods >( runtime, prototype );
	auto entries { runtime->getProperty( prototype, "entries" ) };
	runtime->defineProperty( prototype, iterator_atom.get(), entries, JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE );
	runtime->defineTag( prototype, tag_atom.get(), "URLSearchParams" );

	installIteratorBindings< SearchParamsIterator >(
		runtime, iterator_atom.get(), tag_atom.get(), "URLSearchParams Iterator" );

	auto url_prototype { runtime->getClassProto( BindingClassID< URL >::class_id ) };
	runtime->defineTag( url_prototype, tag_atom.get(), "URL" );
}

} // namespace idhan::js