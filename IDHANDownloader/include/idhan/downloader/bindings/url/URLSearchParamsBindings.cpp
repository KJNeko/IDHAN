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
#include "../conversions/readStringSequences.hpp"
#include "../reflect/BindingHandle.hpp"
#include "../reflect/JSIterator.hpp"
#include "../reflect/callback.hpp"
#include "../reflect/install.hpp"
#include "../reflect/iterator.hpp"
#include "../reflect/pairIteratorValue.hpp"
#include "../reflect/symbols.hpp"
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

std::expected< ada::url_search_params, JSException > readSearchParamsSequence(
	const JSMethod& iterator_method,
	JSAtom iterator_atom )
{
	auto pairs_e { readStringSequences( iterator_method, iterator_atom ) };
	if ( !pairs_e.has_value() ) return std::unexpected { std::move( pairs_e.error() ) };

	ada::url_search_params result;

	for ( const auto& pair : *pairs_e )
	{
		if ( pair.size() != 2 )
		{
			return std::unexpected { JSException::typeError(
				iterator_method.function().context(), "URLSearchParams entries must contain two values" ) };
		}

		result.append( pair[ 0 ], pair[ 1 ] );
	}

	return result;
}

std::expected< ada::url_search_params, JSException > readSearchParamsRecord( const JSObject& record )
{
	ada::url_search_params result;
	auto visited_e { record.forEachOwnEnumerable(
		[ &result, &record ]( const JSValueHandle& key, const JSAtom atom ) -> std::expected< void, JSException >
		{
			auto name_e { key.toString() };

			if ( !name_e.has_value() ) return std::unexpected { std::move( name_e.error() ) };

			auto text_e { record.getProperty( atom ).and_then( &JSValueHandle::toString ) };

			if ( !text_e.has_value() ) return std::unexpected { std::move( text_e.error() ) };

			result.set( *name_e, *text_e );
			return {};
		} ) };

	if ( !visited_e.has_value() ) return std::unexpected { std::move( visited_e.error() ) };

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

			const bool is_record { method.isNullish() };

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

std::expected< std::optional< JSValueHandle >, JSException > SearchParamsCursor::next(
	const std::shared_ptr< JSContext >& context )
{
	if ( position >= owner->size() ) return std::nullopt;

	const auto pair { owner->list()[ position++ ] };

	return pairIteratorValue( context, kind, pair.first, pair.second );
}

struct SearchParamsSymbolAtoms
{
	ScopedJSAtom iterator;
	ScopedJSAtom to_string_tag;
};

static std::expected< SearchParamsSymbolAtoms, JSException > readSearchParamsSymbolAtoms(
	const std::shared_ptr< JSContext >& context )
{
	auto iterator_e { wellKnownSymbol( context, WellKnownSymbol::iterator ) };
	if ( !iterator_e ) return std::unexpected { std::move( iterator_e.error() ) };

	auto tag_e { wellKnownSymbol( context, WellKnownSymbol::toStringTag ) };
	if ( !tag_e ) return std::unexpected { std::move( tag_e.error() ) };

	return SearchParamsSymbolAtoms { std::move( *iterator_e ), std::move( *tag_e ) };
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

static std::expected< void, JSException > tagSearchParamsPrototype(
	const std::shared_ptr< IDHANJSRuntime >& runtime,
	JSAtom tag )
{
	auto prototype_e { runtime->getClassProto( BindingClassID< URLSearchParams >::class_id ) };

	if ( !prototype_e.has_value() ) return std::unexpected { std::move( prototype_e.error() ) };

	return prototype_e->defineTag( tag, "URLSearchParams" );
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

	auto prototype_e { tagSearchParamsPrototype( runtime, symbols.to_string_tag.get() ) };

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
		auto name_e { idhan::js::JSValueHandle::fromString( context, pair.first ) };

		if ( !name_e.has_value() ) return std::unexpected { std::move( name_e.error() ) };

		auto text_e { idhan::js::JSValueHandle::fromString( context, pair.second ) };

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
