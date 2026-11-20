#include "URLSearchParamsBindings.hpp"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "../conversions/convertFromJS.hpp"
#include "../conversions/convertFromNative.hpp"
#include "../reflect/BindingHandle.hpp"
#include "../reflect/callback.hpp"
#include "../reflect/install.hpp"
#include "../reflect/iterator.hpp"
#include "URL.hpp"
#include "URLSearchParams.hpp"
#include "idhan/downloader/IDHANJSRuntime.hpp"
#include "idhan/downloader/handles/JSArray.hpp"
#include "idhan/downloader/handles/JSFunc.hpp"
#include "idhan/downloader/handles/JSMethod.hpp"
#include "idhan/downloader/handles/JSValueHandle.hpp"
#include "idhan/downloader/handles/ScopedJSAtom.hpp"

namespace idhan::js
{

struct SearchParamsBindingData
{
	ScopedJSAtom iterator;

	explicit SearchParamsBindingData( ScopedJSAtom atom ) : iterator( std::move( atom ) ) {}
};

enum class IteratorKind
{
	Keys,
	Values,
	Entries
};

struct SearchParamsIterator
{
	JSValueHandle owner;
	std::size_t position {};
	IteratorKind kind { IteratorKind::Keys };
	bool exhausted { false };

	void markJSValues( JSRuntime* rt, JS_MarkFunc* mark ) const { JS_MarkValue( rt, owner.get(), mark ); }

	[[= Method( "next" )]] std::expected< JSObject, JSException > next();
};

class SearchParamsInputIterator
{
	JSMethod m_next;

	explicit SearchParamsInputIterator( JSMethod next ) : m_next( std::move( next ) ) {}

  public:

	SearchParamsInputIterator( SearchParamsInputIterator&& ) = default;

	static std::expected< SearchParamsInputIterator, JSException > open( const JSMethod& method )
	{
		return method.call()
		    .and_then( JSObject::fromValue )
		    .and_then( []( JSObject iterator ) { return iterator.getMethod( "next" ); } )
		    .transform( []( JSMethod next ) { return SearchParamsInputIterator { std::move( next ) }; } );
	}

	std::expected< std::optional< JSValueHandle >, JSException > next()
	{
		auto result_e { m_next.call().and_then( JSObject::fromValue ) };

		if ( !result_e.has_value() ) return std::unexpected { std::move( result_e.error() ) };

		const auto& result { *result_e };
		auto done_e { result.getProperty( "done" ) };

		if ( !done_e.has_value() ) return std::unexpected { std::move( done_e.error() ) };

		const auto& done { *done_e };

		if ( done.toBool() ) return std::nullopt;

		return result.getProperty( "value" ).transform(
			[]( JSValueHandle value ) { return std::optional< JSValueHandle > { std::move( value ) }; } );
	}

	void closeOnFailure()
	{
		auto iterator_e { JSObject::fromValue( m_next.receiver().duplicate() ) };

		if ( !iterator_e.has_value() ) return;

		const auto& iterator { *iterator_e };
		auto property_e { iterator.getProperty( "return" ) };

		if ( !property_e.has_value() ) return;

		auto& property { *property_e };

		if ( !property.isFunction() ) return;

		auto return_e { JSMethod::bind( iterator.duplicate(), std::move( property ) ) };

		if ( !return_e.has_value() ) return;

		static_cast< void >( return_e->call() );
	}
};

std::expected< std::vector< std::string >, JSException > readSearchParamsPair(
	JSValueHandle value,
	JSAtom iterator_atom )
{
	const auto context { value.context() };

	if ( !value.isObject() )
	{
		return std::unexpected( JSException::typeError( context, "URLSearchParams entries must be iterable objects" ) );
	}

	JSValueHandle method { context, JS_GetProperty( context.get(), value.get(), iterator_atom ) };

	if ( method.isException() ) return std::unexpected( JSException::take( context ) );

	if ( !method.isFunction() )
	{
		return std::unexpected( JSException::typeError( context, "Iterator method must be callable" ) );
	}

	auto iterator_e {
		JSMethod::bind( std::move( value ), std::move( method ) ).and_then( SearchParamsInputIterator::open )
	};

	if ( !iterator_e.has_value() ) return std::unexpected( std::move( iterator_e.error() ) );

	auto& iterator { *iterator_e };
	std::vector< std::string > result;

	while ( true )
	{
		auto step_e { iterator.next() };

		if ( !step_e.has_value() ) return std::unexpected( std::move( step_e.error() ) );

		auto& step { *step_e };

		if ( !step.has_value() ) return result;

		auto text_e { convertFromJS< std::string >( context.get(), step.value().get() ) };

		if ( !text_e.has_value() )
		{
			iterator.closeOnFailure();
			return std::unexpected { std::move( text_e.error() ) };
		}

		result.push_back( std::move( *text_e ) );
	}
}

std::expected< ada::url_search_params, JSException > readSearchParamsSequence(
	const JSMethod& iterator_method,
	JSAtom iterator_atom )
{
	const auto& context { iterator_method.function().context() };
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
			return std::unexpected { std::move( pair_e.error() ) };
		}

		pairs.push_back( std::move( *pair_e ) );
	}

	ada::url_search_params result;

	// Web IDL converts the entire sequence before URLSearchParams validates pair lengths.
	for ( const auto& pair : pairs )
	{
		if ( pair.size() != 2 )
		{
			return std::unexpected(
				JSException::typeError( context, "URLSearchParams entries must contain two values" ) );
		}

		result.append( pair[ 0 ], pair[ 1 ] );
	}

	return result;
}

std::expected< ada::url_search_params, JSException > readSearchParamsRecord( const JSObject& record )
{
	auto keys_e { record.ownKeys() };

	if ( !keys_e.has_value() ) return std::unexpected { std::move( keys_e.error() ) };

	const auto& keys { *keys_e };
	ada::url_search_params result;

	for ( const auto& key : keys )
	{
		auto enumerable_e { record.isOwnEnumerable( key.get() ) };

		if ( !enumerable_e.has_value() ) return std::unexpected { std::move( enumerable_e.error() ) };

		if ( !*enumerable_e ) continue;

		auto name_e { key.toValue().and_then( &JSValueHandle::toString ) };

		if ( !name_e.has_value() ) return std::unexpected { std::move( name_e.error() ) };

		auto text_e { record.getProperty( key.get() ).and_then( &JSValueHandle::toString ) };

		if ( !text_e.has_value() ) return std::unexpected { std::move( text_e.error() ) };

		result.set( *name_e, *text_e );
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
		JSValueHandle init { runtime->wrap( JS_DupValue( ctx, args[ 0 ] ) ) };

		if ( init.isObject() )
		{
			const auto class_id { BindingClassID< SearchParamsBindingData >::class_id.load() };
			JSValueHandle binding { runtime->wrap( JS_GetClassProto( ctx, class_id ) ) };

			if ( binding.isException() ) return JS_EXCEPTION;

			const auto* data { bindingInstance< SearchParamsBindingData >( ctx, binding.get() ) };

			if ( data == nullptr ) return JS_EXCEPTION;

			JSValueHandle method { runtime->wrap( JS_GetProperty( ctx, init.get(), data->iterator.get() ) ) };

			if ( method.isException() ) return JS_EXCEPTION;

			const bool is_record { method.isUndefined() || method.isNull() };

			if ( is_record )
			{
				auto params_e { JSObject::fromValue( std::move( init ) ).and_then( readSearchParamsRecord ) };

				if ( !params_e.has_value() ) return std::move( params_e.error() ).raise( ctx );

				instance->list() = std::move( *params_e );
			}
			else
			{
				if ( !method.isFunction() ) return JS_ThrowTypeError( ctx, "Iterator method must be callable" );

				auto iterator_method_e { JSMethod::bind( std::move( init ), std::move( method ) ) };

				if ( !iterator_method_e.has_value() ) return std::move( iterator_method_e.error() ).raise( ctx );

				auto& iterator_method { *iterator_method_e };
				auto params_e { readSearchParamsSequence( iterator_method, data->iterator.get() ) };

				if ( !params_e.has_value() ) return std::move( params_e.error() ).raise( ctx );

				instance->list() = std::move( *params_e );
			}
		}
		else
		{
			auto text_e { convertFromJS< std::string >( ctx, init.get() ) };

			if ( !text_e.has_value() ) return std::move( text_e.error() ).raise( ctx );

			instance->list() = ada::url_search_params { *text_e };
		}
	}

	JSValueHandle prototype { runtime->wrap( JS_GetPropertyStr( ctx, new_target, "prototype" ) ) };

	if ( prototype.isException() ) return JS_EXCEPTION;

	std::shared_ptr< URLSearchParams > params { std::move( instance ) };

	return wrapNativeObject< URLSearchParams >( ctx, std::move( params ), prototype.get() );
}

struct SearchParamsMethods
{
	[[= Method( "forEach" )]] static std::expected< void, JSException > forEach(
		const JSObject& receiver,
		JSFunc callback,
		std::optional< JSValueHandle > this_arg );

	[[= Method( "keys" )]] static std::expected< JSObject, JSException > keys( const JSObject& receiver );

	[[= Method( "values" )]] static std::expected< JSObject, JSException > values( const JSObject& receiver );

	[[= Method( "entries" )]] static std::expected< JSObject, JSException > entries( const JSObject& receiver );
};

static std::expected< JSValueHandle, JSException > searchParamsString(
	const std::shared_ptr< JSContext >& context,
	std::string_view text )
{
	JSValueHandle value { context, JS_NewStringLen( context.get(), text.data(), text.size() ) };

	if ( value.isException() ) return std::unexpected { JSException::take( context ) };

	return value;
}

std::expected< void, JSException > SearchParamsMethods::forEach(
	const JSObject& receiver,
	JSFunc callback,
	std::optional< JSValueHandle > this_arg )
{
	const auto& context { receiver.context() };
	auto* params { bindingInstance< URLSearchParams >( context.get(), receiver.get() ) };

	if ( params == nullptr ) return std::unexpected { JSException::take( context ) };

	const JSValueHandle undefined { context, JS_UNDEFINED };
	const auto& callback_receiver { this_arg ? *this_arg : undefined };

	for ( std::size_t index {}; index < params->size(); ++index )
	{
		const auto pair { params->list()[ index ] };
		auto name_e { searchParamsString( context, pair.first ) };

		if ( !name_e.has_value() ) return std::unexpected { std::move( name_e.error() ) };

		auto text_e { searchParamsString( context, pair.second ) };

		if ( !text_e.has_value() ) return std::unexpected { std::move( text_e.error() ) };

		const auto& name { *name_e };
		const auto& text { *text_e };
		JSValue arguments[] { text.get(), name.get(), receiver.get() };
		auto result_e { callback.callWithReceiver( callback_receiver, 3, arguments ) };

		if ( !result_e.has_value() ) return std::unexpected { std::move( result_e.error() ) };
	}

	return {};
}

static std::expected< JSObject, JSException > createSearchParamsIterator( const JSObject& receiver, IteratorKind kind )
{
	const auto& context { receiver.context() };
	const auto* params { bindingInstance< URLSearchParams >( context.get(), receiver.get() ) };

	if ( params == nullptr ) return std::unexpected { JSException::take( context ) };

	auto iterator { std::make_shared< SearchParamsIterator >() };
	iterator->owner = receiver.duplicate();
	iterator->kind = kind;
	return JSObject::fromValue( JSValueHandle { context, wrapNativeObject( context.get(), std::move( iterator ) ) } );
}

std::expected< JSObject, JSException > SearchParamsMethods::keys( const JSObject& receiver )
{
	return createSearchParamsIterator( receiver, IteratorKind::Keys );
}

std::expected< JSObject, JSException > SearchParamsMethods::values( const JSObject& receiver )
{
	return createSearchParamsIterator( receiver, IteratorKind::Values );
}

std::expected< JSObject, JSException > SearchParamsMethods::entries( const JSObject& receiver )
{
	return createSearchParamsIterator( receiver, IteratorKind::Entries );
}

std::expected< JSObject, JSException > SearchParamsIterator::next()
{
	const auto& context { owner.context() };
	auto* ctx { context.get() };
	const auto* params { bindingInstance< URLSearchParams >( ctx, owner.get() ) };

	if ( params == nullptr ) return std::unexpected { JSException::take( context ) };

	const bool done { exhausted || position >= params->size() };
	exhausted = done;
	auto result_e { JSObject::create( context ) };

	if ( !result_e.has_value() ) return result_e;

	auto& result { *result_e };
	JSValueHandle done_value { context, JS_NewBool( ctx, done ) };
	auto done_e { result.setProperty( "done", done_value ) };

	if ( !done_e.has_value() ) return std::unexpected { std::move( done_e.error() ) };

	JSValueHandle value { context, JS_UNDEFINED };

	if ( !done )
	{
		const auto pair { params->list()[ position++ ] };

		if ( kind == IteratorKind::Entries )
		{
			auto name_e { searchParamsString( context, pair.first ) };

			if ( !name_e.has_value() ) return std::unexpected { std::move( name_e.error() ) };

			auto text_e { searchParamsString( context, pair.second ) };

			if ( !text_e.has_value() ) return std::unexpected { std::move( text_e.error() ) };

			auto entry_e { JSArray::create( context ) };

			if ( !entry_e.has_value() ) return std::unexpected { std::move( entry_e.error() ) };

			auto& entry { *entry_e };
			auto name_status_e { entry.setElement( 0, *name_e ) };

			if ( !name_status_e.has_value() ) return std::unexpected { std::move( name_status_e.error() ) };

			auto text_status_e { entry.setElement( 1, *text_e ) };

			if ( !text_status_e.has_value() ) return std::unexpected { std::move( text_status_e.error() ) };

			value = std::move( entry );
		}
		else
		{
			auto item_e { searchParamsString( context, kind == IteratorKind::Keys ? pair.first : pair.second ) };

			if ( !item_e.has_value() ) return std::unexpected { std::move( item_e.error() ) };

			value = std::move( *item_e );
		}
	}

	auto value_e { result.setProperty( "value", value ) };

	if ( !value_e.has_value() ) return std::unexpected { std::move( value_e.error() ) };

	return result_e;
}

std::expected< void, JSException > installURLSearchParamsBindings( const std::shared_ptr< IDHANJSRuntime >& runtime )
{
	auto class_bindings_e {
		installClassBindings< URLSearchParams >( runtime, checkedBindingCallback< constructSearchParams >, 0 )
	};

	if ( !class_bindings_e.has_value() ) return std::unexpected { std::move( class_bindings_e.error() ) };
	auto binding_class_e { registerBindingClass< SearchParamsBindingData >( runtime, "URLBindingData" ) };

	if ( !binding_class_e.has_value() ) return std::unexpected { std::move( binding_class_e.error() ) };

	const auto& binding_class { *binding_class_e };

	auto global_e { JSObject::global( runtime->sharedContext() ) };

	if ( !global_e.has_value() ) return std::unexpected { std::move( global_e.error() ) };

	auto& global { *global_e };
	auto symbol_e { global.getProperty( "Symbol" ).and_then( JSObject::fromValue ) };

	if ( !symbol_e.has_value() ) return std::unexpected { std::move( symbol_e.error() ) };

	auto& symbol { *symbol_e };
	auto iterator_symbol_e { symbol.getProperty( "iterator" ) };

	if ( !iterator_symbol_e.has_value() ) return std::unexpected { std::move( iterator_symbol_e.error() ) };

	auto& iterator_symbol { *iterator_symbol_e };
	auto tag_symbol_e { symbol.getProperty( "toStringTag" ) };

	if ( !tag_symbol_e.has_value() ) return std::unexpected { std::move( tag_symbol_e.error() ) };

	auto& tag_symbol { *tag_symbol_e };

	auto iterator_atom_e { ScopedJSAtom::fromValue( iterator_symbol ) };

	if ( !iterator_atom_e.has_value() ) return std::unexpected { std::move( iterator_atom_e.error() ) };

	auto& iterator_atom { *iterator_atom_e };
	auto tag_atom_e { ScopedJSAtom::fromValue( tag_symbol ) };

	if ( !tag_atom_e.has_value() ) return std::unexpected { std::move( tag_atom_e.error() ) };

	auto& tag_atom { *tag_atom_e };

	JSValueHandle null_prototype { runtime->sharedContext(), JS_NULL };
	auto binding_e { JSObject::createClassObject( runtime->sharedContext(), null_prototype, binding_class ) };

	if ( !binding_e.has_value() ) return std::unexpected { std::move( binding_e.error() ) };

	auto& binding { *binding_e };
	auto data {
		std::make_shared< SearchParamsBindingData >( iterator_atom.duplicateForRuntime( runtime->context() ) )
	};
	auto handle { std::make_unique< BindingHandle< SearchParamsBindingData > >( std::move( data ) ) };
	binding.setOpaque( handle.release() );
	auto binding_proto_e { runtime->setClassProto( binding_class, binding ) };

	if ( !binding_proto_e.has_value() ) return std::unexpected { std::move( binding_proto_e.error() ) };

	auto prototype_e { runtime->getClassProto( BindingClassID< URLSearchParams >::class_id ) };

	if ( !prototype_e.has_value() ) return std::unexpected { std::move( prototype_e.error() ) };

	auto& prototype { *prototype_e };
	auto bindings_e { installPrototypeBindings< SearchParamsMethods >( prototype ) };

	if ( !bindings_e.has_value() ) return std::unexpected { std::move( bindings_e.error() ) };
	auto entries_e { prototype.getProperty( "entries" ) };

	if ( !entries_e.has_value() ) return std::unexpected { std::move( entries_e.error() ) };

	auto& entries { *entries_e };
	auto property_e {
		prototype.defineProperty( iterator_atom.get(), entries, JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE )
	};

	if ( !property_e.has_value() ) return std::unexpected { std::move( property_e.error() ) };
	auto tag_result_e { prototype.defineTag( tag_atom.get(), "URLSearchParams" ) };

	if ( !tag_result_e.has_value() ) return std::unexpected { std::move( tag_result_e.error() ) };

	auto iterator_bindings_e { installIteratorBindings< SearchParamsIterator >(
		runtime, iterator_atom.get(), tag_atom.get(), "URLSearchParams Iterator" ) };

	if ( !iterator_bindings_e.has_value() ) return std::unexpected { std::move( iterator_bindings_e.error() ) };

	auto url_prototype_e { runtime->getClassProto( BindingClassID< URL >::class_id ) };

	if ( !url_prototype_e.has_value() ) return std::unexpected { std::move( url_prototype_e.error() ) };

	auto& url_prototype { *url_prototype_e };
	auto url_tag_e { url_prototype.defineTag( tag_atom.get(), "URL" ) };

	if ( !url_tag_e.has_value() ) return std::unexpected { std::move( url_tag_e.error() ) };

	return {};
}

} // namespace idhan::js
