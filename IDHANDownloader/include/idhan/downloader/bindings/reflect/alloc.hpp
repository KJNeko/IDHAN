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
#include "callback.hpp"
#include "helpers.hpp"
#include "idhan/downloader/IDHANJSRuntime.hpp"
#include "idhan/downloader/bindings/conversions/canConvert.hpp"
#include "idhan/downloader/bindings/conversions/convertTo.hpp"
#include "quickjs.h"

namespace idhan::js
{

template < typename T >
void markBinding( JSRuntime* runtime, JSValueConst value, JS_MarkFunc* mark )
{
	if constexpr ( requires( const T& instance ) { instance.markJSValues( runtime, mark ); } )
	{
		const auto* instance { static_cast< const T* >( JS_GetOpaque( value, BindingClassID< T >::class_id ) ) };

		if ( instance != nullptr ) instance->markJSValues( runtime, mark );
	}
}

template < typename T >
void deallocJSObject( JSRuntime*, JSValue value ) noexcept
{
	auto* instance = static_cast< T* >( JS_GetOpaque( value, BindingClassID< T >::class_id ) );

	delete instance;
}

template < typename T, std::meta::info constructor, std::size_t ParamIndex = 0, typename... Converted >
std::expected< std::unique_ptr< T >, JSValue > allocJSObjectConverted(
	JSContext* ctx,
	int argument_count,
	JSValueConst* arguments,
	Converted&&... converted )
{
	constexpr auto parameters { std::define_static_array( std::meta::parameters_of( constructor ) ) };
	constexpr auto required_count { requiredArgumentCount( constructor ) };

	if ( argument_count < static_cast< int >( required_count ) )
	{
		return std::unexpected( JS_ThrowTypeError(
			ctx, "Expected at least %d args, got %d", static_cast< int >( required_count ), argument_count ) );
	}

	if constexpr ( ParamIndex == parameters.size() )
	{
		return std::make_unique< T >( std::forward< Converted >( converted )... );
	}
	else
	{
		using Argument = std::remove_cvref_t< typename[:std::meta::type_of( parameters[ ParamIndex ] ):] >;

		const JSValueConst value { ParamIndex < argument_count ? arguments[ ParamIndex ] : JS_UNDEFINED };
		auto argument_e { convertTo< Argument >( ctx, value ) };

		if ( !argument_e.has_value() )
		{
			return std::unexpected( JS_EXCEPTION );
		}

		return allocJSObjectConverted< T, constructor, ParamIndex + 1 >(
			ctx,
			argument_count,
			arguments,
			std::forward< Converted >( converted )...,
			std::move( argument_e.value() ) );
	}
}

template < typename T >
std::expected< std::unique_ptr< T >, JSValue > createFromArgs( JSContext* ctx, int argc, JSValueConst* args )
{
	static constexpr auto constructors { getConstructorBindings( ^^T ) };
	constexpr auto class_name { std::define_static_string( std::meta::identifier_of( ^^T ) ) };

	if constexpr ( constructors.empty() )
	{
		if constexpr ( std::is_default_constructible_v< T > ) return std::make_unique< T >();

		return std::unexpected( JS_ThrowTypeError( ctx, "No public constructor for %s", class_name ) );
	}
	else if constexpr ( constructors.size() == 1 )
	{
		return allocJSObjectConverted< T, constructors[ 0 ] >( ctx, argc, args );
	}
	else
	{
		std::optional< std::size_t > selected;
		std::size_t index {};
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

			template for ( constexpr auto parameter : parameters )
			{
				using Argument = std::remove_cvref_t< typename[:std::meta::type_of( parameter ):] >;
				JSValueConst value { parameter_index < effective_count ? args[ parameter_index ] : JS_UNDEFINED };

				if ( !canConvert< Argument >( &value ) )
				{
					matches = false;
					break;
				}

				++parameter_index;
			}

			if ( !matches ) continue;

			if ( selected.has_value() )
			{
				return std::unexpected( JS_ThrowTypeError( ctx, "Ambiguous constructor call for %s", class_name ) );
			}

			selected = candidate_index;
		}

		if ( !selected.has_value() )
		{
			return std::unexpected( JS_ThrowTypeError( ctx, "No matching constructor for %s", class_name ) );
		}

		index = 0;

		template for ( constexpr auto constructor : constructors )
		{
			if ( selected.value() == index++ ) return allocJSObjectConverted< T, constructor >( ctx, argc, args );
		}

		return std::unexpected( JS_ThrowInternalError( ctx, "Invalid constructor selection for %s", class_name ) );
	}
}

template < typename T >
JSClassID registerBindingClass( const std::shared_ptr< IDHANJSRuntime >& runtime, const char* name )
{
	std::call_once( BindingClassID< T >::registration, [] { JS_NewClassID( &BindingClassID< T >::class_id ); } );
	const auto class_id { BindingClassID< T >::class_id };

	if ( runtime->isRegisteredClass( class_id ) ) return class_id;

	const JSClassDef definition { .class_name = name, .finalizer = deallocJSObject< T >, .gc_mark = markBinding< T > };

	if ( runtime->newClass( class_id, &definition ) < 0 )
	{
		throw std::runtime_error( "Failed to register native JS class" );
	}

	return class_id;
}

template < typename T >
JSValue allocJSObjectUnchecked( JSContext* ctx, JSValueConst new_target, int argument_count, JSValueConst* args )
{
	auto instance_e { createFromArgs< T >( ctx, argument_count, args ) };

	if ( !instance_e.has_value() ) return instance_e.error();

	auto& instance { instance_e.value() };
	const JSValue proto { JS_GetPropertyStr( ctx, new_target, "prototype" ) };

	if ( JS_IsException( proto ) ) return JS_EXCEPTION;

	const JSValue object { JS_NewObjectProtoClass( ctx, proto, BindingClassID< T >::class_id ) };
	JS_FreeValue( ctx, proto );

	if ( JS_IsException( object ) ) return object;

	JS_SetOpaque( object, instance.release() );
	return object;
}

template < typename T >
JSValue allocJSObject( JSContext* ctx, JSValueConst new_target, int argument_count, JSValueConst* args )
{
	return checkedBindingCallback< allocJSObjectUnchecked< T > >( ctx, new_target, argument_count, args );
}

} // namespace idhan::js
