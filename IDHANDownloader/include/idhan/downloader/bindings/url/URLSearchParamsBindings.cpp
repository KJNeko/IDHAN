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
#include "../reflect/JSIterator.hpp"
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

	explicit SearchParamsBindingData( ScopedJSAtom atom ) noexcept : iterator( std::move( atom ) ) {}
};

enum class IteratorKind
{
	Keys,
	Values,
	Entries
};

struct SearchParamsCursor
{
	std::shared_ptr< const URLSearchParams > owner;
	IteratorKind kind;
	std::size_t position {};

	std::expected< std::optional< JSValueHandle >, JSException > next( const std::shared_ptr< JSContext >& context );
};

struct SearchParamsIterator
{
	JSIterator< SearchParamsCursor > iterator;

	SearchParamsIterator( std::shared_ptr< const URLSearchParams > params, IteratorKind iterator_kind ) :
	  iterator( SearchParamsCursor { std::move( params ), iterator_kind } )
	{}

	[[= Method( "next" )]] std::expected< JSObject, JSException > next( const JSObject& receiver )
	{
		return iterator.next( receiver );
	}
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

static std::expected< JSValueHandle, JSException > searchParamsString(
	const std::shared_ptr< JSContext >& context,
	std::string_view text )
{
	JSValueHandle value { context, JS_NewStringLen( context.get(), text.data(), text.size() ) };

	if ( value.isException() ) return std::unexpected { JSException::take( context ) };

	return value;
}

std::expected< std::optional< JSValueHandle >, JSException > SearchParamsCursor::next(
	const std::shared_ptr< JSContext >& context )
{
	if ( position >= owner->size() ) return std::nullopt;

	const auto pair { owner->list()[ position++ ] };

	if ( kind != IteratorKind::Entries )
	{
		auto item_e { searchParamsString( context, kind == IteratorKind::Keys ? pair.first : pair.second ) };

		if ( !item_e.has_value() ) return std::unexpected { std::move( item_e.error() ) };

		auto& item { *item_e };
		return std::optional< JSValueHandle > { std::move( item ) };
	}

	auto name_e { searchParamsString( context, pair.first ) };

	if ( !name_e.has_value() ) return std::unexpected { std::move( name_e.error() ) };

	auto text_e { searchParamsString( context, pair.second ) };

	if ( !text_e.has_value() ) return std::unexpected { std::move( text_e.error() ) };

	auto entry_e { JSArray::create( context ) };

	if ( !entry_e.has_value() ) return std::unexpected { std::move( entry_e.error() ) };

	auto& entry { *entry_e };
	const auto& name { *name_e };
	auto name_status_e { entry.setElement( 0, name ) };

	if ( !name_status_e.has_value() ) return std::unexpected { std::move( name_status_e.error() ) };

	const auto& text { *text_e };
	auto text_status_e { entry.setElement( 1, text ) };

	if ( !text_status_e.has_value() ) return std::unexpected { std::move( text_status_e.error() ) };

	return std::optional< JSValueHandle > { std::move( entry ) };
}

struct SearchParamsSymbolAtoms
{
	ScopedJSAtom iterator;
	ScopedJSAtom to_string_tag;
};

static std::expected< SearchParamsSymbolAtoms, JSException > readSearchParamsSymbolAtoms(
	const std::shared_ptr< JSContext >& context )
{
	auto global_e { JSObject::global( context ) };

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
	return SearchParamsSymbolAtoms { std::move( iterator_atom ), std::move( tag_atom ) };
}

static std::expected< void, JSException > installSearchParamsBindingData(
	const std::shared_ptr< IDHANJSRuntime >& runtime,
	JSClassID binding_class,
	const ScopedJSAtom& iterator_atom )
{
	JSValueHandle null_prototype { runtime->sharedContext(), JS_NULL };
	auto binding_e { JSObject::createClassObject( runtime->sharedContext(), null_prototype, binding_class ) };

	if ( !binding_e.has_value() ) return std::unexpected { std::move( binding_e.error() ) };

	auto& binding { *binding_e };
	auto data {
		std::make_shared< SearchParamsBindingData >( iterator_atom.duplicateForRuntime( runtime->context() ) )
	};
	auto handle { std::make_unique< BindingHandle< SearchParamsBindingData > >( std::move( data ) ) };
	binding.setOpaque( handle.release() );
	return runtime->setClassProto( binding_class, binding );
}

static std::expected< void, JSException > installSearchParamsPrototypeSymbols(
	const std::shared_ptr< IDHANJSRuntime >& runtime,
	const SearchParamsSymbolAtoms& symbols )
{
	auto prototype_e { runtime->getClassProto( BindingClassID< URLSearchParams >::class_id ) };

	if ( !prototype_e.has_value() ) return std::unexpected { std::move( prototype_e.error() ) };

	auto& prototype { *prototype_e };
	auto entries_e { prototype.getProperty( "entries" ) };

	if ( !entries_e.has_value() ) return std::unexpected { std::move( entries_e.error() ) };

	auto& entries { *entries_e };
	auto property_e {
		prototype.defineProperty( symbols.iterator.get(), entries, JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE )
	};

	if ( !property_e.has_value() ) return std::unexpected { std::move( property_e.error() ) };

	return prototype.defineTag( symbols.to_string_tag.get(), "URLSearchParams" );
}

static std::expected< void, JSException > tagURLPrototype(
	const std::shared_ptr< IDHANJSRuntime >& runtime,
	JSAtom tag_atom )
{
	auto url_prototype_e { runtime->getClassProto( BindingClassID< URL >::class_id ) };

	if ( !url_prototype_e.has_value() ) return std::unexpected { std::move( url_prototype_e.error() ) };

	auto& url_prototype { *url_prototype_e };
	return url_prototype.defineTag( tag_atom, "URL" );
}

std::expected< void, JSException > installURLSearchParamsBindings( const std::shared_ptr< IDHANJSRuntime >& runtime )
{
	auto class_bindings_e {
		installClassBindings< URLSearchParams >( runtime, checkedBindingCallback< constructSearchParams >, 0 )
	};

	if ( !class_bindings_e.has_value() ) return std::unexpected { std::move( class_bindings_e.error() ) };

	auto binding_class_e { registerBindingClass< SearchParamsBindingData >( runtime, "URLBindingData" ) };

	if ( !binding_class_e.has_value() ) return std::unexpected { std::move( binding_class_e.error() ) };

	auto symbols_e { readSearchParamsSymbolAtoms( runtime->sharedContext() ) };

	if ( !symbols_e.has_value() ) return std::unexpected { std::move( symbols_e.error() ) };

	const auto& binding_class { *binding_class_e };
	const auto& symbols { *symbols_e };
	auto binding_data_e { installSearchParamsBindingData( runtime, binding_class, symbols.iterator ) };

	if ( !binding_data_e.has_value() ) return std::unexpected { std::move( binding_data_e.error() ) };

	auto prototype_e { installSearchParamsPrototypeSymbols( runtime, symbols ) };

	if ( !prototype_e.has_value() ) return std::unexpected { std::move( prototype_e.error() ) };

	auto iterator_bindings_e { installIteratorBindings< SearchParamsIterator >(
		runtime, symbols.iterator.get(), symbols.to_string_tag.get(), "URLSearchParams Iterator" ) };

	if ( !iterator_bindings_e.has_value() ) return std::unexpected { std::move( iterator_bindings_e.error() ) };

	return tagURLPrototype( runtime, symbols.to_string_tag.get() );
}

} // namespace idhan::js

std::expected< void, idhan::js::JSException > URLSearchParams::forEach(
	const idhan::js::JSObject& receiver,
	idhan::js::JSFunc callback,
	std::optional< idhan::js::JSValueHandle > this_arg ) const
{
	const auto& context { receiver.context() };
	const idhan::js::JSValueHandle undefined { context, JS_UNDEFINED };
	const auto& callback_receiver { this_arg ? *this_arg : undefined };

	for ( std::size_t index {}; index < size(); ++index )
	{
		const auto pair { list()[ index ] };
		auto name_e { idhan::js::searchParamsString( context, pair.first ) };

		if ( !name_e.has_value() ) return std::unexpected { std::move( name_e.error() ) };

		auto text_e { idhan::js::searchParamsString( context, pair.second ) };

		if ( !text_e.has_value() ) return std::unexpected { std::move( text_e.error() ) };

		const auto& name { *name_e };
		const auto& text { *text_e };
		JSValue arguments[] { text.get(), name.get(), receiver.get() };
		auto result_e { callback.callWithReceiver( callback_receiver, 3, arguments ) };

		if ( !result_e.has_value() ) return std::unexpected { std::move( result_e.error() ) };
	}

	return {};
}

std::shared_ptr< idhan::js::SearchParamsIterator > URLSearchParams::keys() const
{
	return std::make_shared< idhan::js::SearchParamsIterator >( shared_from_this(), idhan::js::IteratorKind::Keys );
}

std::shared_ptr< idhan::js::SearchParamsIterator > URLSearchParams::values() const
{
	return std::make_shared< idhan::js::SearchParamsIterator >( shared_from_this(), idhan::js::IteratorKind::Values );
}

std::shared_ptr< idhan::js::SearchParamsIterator > URLSearchParams::entries() const
{
	return std::make_shared< idhan::js::SearchParamsIterator >( shared_from_this(), idhan::js::IteratorKind::Entries );
}
