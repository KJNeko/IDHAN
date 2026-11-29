#pragma once

#include <algorithm>
#include <cstddef>
#include <expected>
#include <memory>
#include <meta>
#include <optional>
#include <stdexcept>
#include <type_traits>
#include <utility>

#include "BindingClassID.hpp"
#include "BindingHandle.hpp"
#include "callback.hpp"
#include "helpers.hpp"
#include "idhan/downloader/IDHANJSRuntime.hpp"
#include "idhan/downloader/bindings/conversions/canConvert.hpp"
#include "idhan/downloader/bindings/conversions/convertFromJS.hpp"
#include "quickjs.h"

namespace idhan::js
{

template < typename T >
void markBinding( JSRuntime* runtime, JSValueConst value, JS_MarkFunc* mark )
{
	const auto* handle { bindingHandle< T >( value ) };

	if ( handle == nullptr ) return;

	for ( const auto& cached : handle->m_cached ) cached.mark( runtime, mark );

	if constexpr ( requires( const T& instance ) { instance.markJSValues( runtime, mark ); } )
	{
		handle->m_instance->markJSValues( runtime, mark );
	}
}

template < typename T >
void deallocJSObject( JSRuntime*, JSValue value ) noexcept
{
	delete bindingHandle< T >( value );
}

template < typename T, std::meta::info constructor, std::size_t ParamIndex = 0, typename... Converted >
std::expected< std::unique_ptr< T >, JSException > allocJSObjectConverted(
	JSContext* ctx,
	int argument_count,
	JSValueConst* arguments,
	Converted&&... converted )
{
	constexpr auto parameters { std::define_static_array( std::meta::parameters_of( constructor ) ) };
	constexpr auto required_count { requiredArgumentCount( constructor ) };

	if constexpr ( ParamIndex == 0 )
	{
		if ( argument_count < static_cast< int >( required_count ) )
		{
			JS_ThrowTypeError(
				ctx, "Expected at least %d args, got %d", static_cast< int >( required_count ), argument_count );

			return std::unexpected { JSException::take( IDHANJSRuntime::fromContext( ctx )->sharedContext() ) };
		}
	}

	if constexpr ( ParamIndex == parameters.size() )
	{
		return std::make_unique< T >( std::forward< Converted >( converted )... );
	}
	else
	{
		using Parameter = typename[:std::meta::type_of( parameters[ ParamIndex ] ):];
		using Argument = std::remove_cvref_t< Parameter >;

		const JSValueConst value {
			static_cast< int >( ParamIndex ) < argument_count ? arguments[ ParamIndex ] : JS_UNDEFINED
		};
		auto argument_e { convertFromJS< Argument >( ctx, value ) };

		if ( !argument_e.has_value() )
		{
			return std::unexpected { std::move( argument_e.error() ) };
		}

		auto& argument { *argument_e };

		return allocJSObjectConverted< T, constructor, ParamIndex + 1 >(
			ctx,
			argument_count,
			arguments,
			std::forward< Converted >( converted )...,
			std::forward< Parameter >( argument ) );
	}
}

template < typename T >
std::expected< std::unique_ptr< T >, JSException > createFromArgs( JSContext* ctx, int argc, JSValueConst* args )
{
	static constexpr auto constructors { getConstructorBindings( ^^T ) };
	static_assert( !constructors.empty(), "A reflected JavaScript constructor requires a Constructor annotation" );

	if constexpr ( constructors.size() == 1 )
	{
		return allocJSObjectConverted< T, constructors[ 0 ] >( ctx, argc, args );
	}
	else
	{
		std::optional< std::size_t > exact_selected;
		std::optional< std::size_t > coercible_selected;
		std::size_t exact_matches {};
		std::size_t coercible_matches {};
		std::size_t index {};
		constexpr auto class_name { std::define_static_string( std::meta::identifier_of( ^^T ) ) };
		const auto effective_count { std::min( static_cast< std::size_t >( argc ), maximumArgumentCount( ^^T ) ) };

		template for ( constexpr auto constructor : constructors )
		{
			const auto candidate_index { index++ };
			static constexpr auto parameters { std::define_static_array( std::meta::parameters_of( constructor ) ) };
			constexpr auto required { requiredArgumentCount( constructor ) };

			if ( effective_count < required ) continue;

			if ( effective_count > parameters.size() ) continue;

			std::size_t parameter_index {};
			bool matches { true };
			bool is_exact { true };

			template for ( constexpr auto parameter : parameters )
			{
				using Argument = std::remove_cvref_t< typename[:std::meta::type_of( parameter ):] >;
				JSValueConst value { parameter_index < effective_count ? args[ parameter_index ] : JS_UNDEFINED };
				const auto match { matchFromJS< Argument >( ctx, value ) };

				if ( match == ConversionMatch::none )
				{
					matches = false;
					break;
				}

				if ( match == ConversionMatch::coercible ) is_exact = false;
				++parameter_index;
			}

			if ( !matches ) continue;

			if ( is_exact )
			{
				exact_selected = candidate_index;
				++exact_matches;
			}
			else
			{
				coercible_selected = candidate_index;
				++coercible_matches;
			}
		}

		if ( exact_matches > 1 || ( exact_matches == 0 && coercible_matches > 1 ) )
		{
			JS_ThrowTypeError( ctx, "Ambiguous constructor call for %s", class_name );

			return std::unexpected { JSException::take( IDHANJSRuntime::fromContext( ctx )->sharedContext() ) };
		}

		const auto selected { exact_matches == 1 ? exact_selected : coercible_selected };

		if ( !selected.has_value() )
		{
			JS_ThrowTypeError( ctx, "No matching constructor for %s", class_name );

			return std::unexpected { JSException::take( IDHANJSRuntime::fromContext( ctx )->sharedContext() ) };
		}

		index = 0;

		template for ( constexpr auto constructor : constructors )
		{
			if ( selected.value() == index++ ) return allocJSObjectConverted< T, constructor >( ctx, argc, args );
		}

		JS_ThrowInternalError( ctx, "Invalid constructor selection for %s", class_name );

		return std::unexpected { JSException::take( IDHANJSRuntime::fromContext( ctx )->sharedContext() ) };
	}
}

template < typename T >
std::expected< JSClassID, JSException > registerBindingClass(
	const std::shared_ptr< IDHANJSRuntime >& runtime,
	const char* name )
{
	const auto class_id { allocateBindingClassID< T >() };

	if ( runtime->isRegisteredClass( class_id ) ) return class_id;

	const JSClassDef definition {
		.class_name = name,
		.finalizer = deallocJSObject< T >,
		.gc_mark = markBinding< T >,
		.call = nullptr,
		.exotic = nullptr,
	};

	if ( runtime->newClass( class_id, &definition ) < 0 )
	{
		return std::unexpected { JSException { "Failed to register native JavaScript class" } };
	}

	return class_id;
}

template < typename T >
JSValue allocJSObjectUnchecked( JSContext* ctx, JSValueConst new_target, int argument_count, JSValueConst* args )
{
	auto instance_e { createFromArgs< T >( ctx, argument_count, args ) };

	if ( !instance_e.has_value() ) return std::move( instance_e.error() ).raise( ctx );

	const JSValueHandle proto { ctx, JS_GetPropertyStr( ctx, new_target, "prototype" ) };

	if ( proto.isException() ) return JS_EXCEPTION;

	std::shared_ptr< T > instance { std::move( *instance_e ) };

	return wrapNativeObject< T >( ctx, std::move( instance ), proto.get() );
}

template < typename T >
JSValue allocJSObject( JSContext* ctx, JSValueConst new_target, int argument_count, JSValueConst* args )
{
	return checkedBindingCallback< allocJSObjectUnchecked< T > >( ctx, new_target, argument_count, args );
}

} // namespace idhan::js
