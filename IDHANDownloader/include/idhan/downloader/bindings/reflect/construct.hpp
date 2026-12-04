#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <expected>
#include <format>
#include <memory>
#include <meta>
#include <type_traits>
#include <utility>
#include <vector>

#include "BindingHandle.hpp"
#include "Constructor.hpp"
#include "arguments.hpp"
#include "callback.hpp"
#include "helpers.hpp"
#include "idhan/downloader/IDHANJSRuntime.hpp"
#include "idhan/downloader/bindings/conversions/canConvert.hpp"
#include "quickjs.h"

namespace idhan::js
{

consteval auto getConstructorBindings( const std::meta::info type )
{
	std::vector< std::meta::info > constructors;

	for ( const auto member : getPublicMembers( type ) )
	{
		if ( !std::meta::is_constructor( member ) ) continue;

		if ( std::meta::is_copy_constructor( member ) ) continue;

		if ( std::meta::is_move_constructor( member ) ) continue;

		if ( !hasAnnotation< Constructor >( member ) ) continue;

		constructors.push_back( member );
	}

	return std::define_static_array( constructors );
}

consteval std::size_t maximumArgumentCount( const std::meta::info type )
{
	std::size_t count {};

	for ( const auto constructor : getConstructorBindings( type ) )
		count = std::max( count, std::meta::parameters_of( constructor ).size() );

	return count;
}

// An overloaded JavaScript constructor reports its minimum required arity.
consteval std::size_t constructorLength( const std::meta::info type )
{
	const auto constructors { getConstructorBindings( type ) };

	if ( constructors.empty() ) return 0;

	auto count { requiredArgumentCount( constructors[ 0 ] ) };

	for ( const auto constructor : constructors ) count = std::min( count, requiredArgumentCount( constructor ) );

	return count;
}

template < typename T, std::meta::info constructor >
std::expected< std::unique_ptr< T >, JSException > constructFromArgs( JSContext* ctx, int argc, JSValueConst* args )
{
	using Result = std::expected< std::unique_ptr< T >, JSException >;

	const auto construct { []< typename... Arguments >( Arguments&&... converted )
	                       { return std::make_unique< T >( std::forward< Arguments >( converted )... ); } };

	return callWithJSArguments< Result, constructor, 0 >( ctx, argc, args, construct );
}

template < typename T >
std::expected< std::unique_ptr< T >, JSException > createFromArgs( JSContext* ctx, int argc, JSValueConst* args )
{
	static constexpr auto constructors { getConstructorBindings( ^^T ) };
	static_assert( !constructors.empty(), "A reflected JavaScript constructor requires a Constructor annotation" );

	if constexpr ( constructors.size() == 1 )
	{
		auto count_e { checkArgumentCount< constructors[ 0 ] >( ctx, argc ) };
		if ( !count_e ) return std::unexpected { std::move( count_e.error() ) };

		return constructFromArgs< T, constructors[ 0 ] >( ctx, argc, args );
	}
	else
	{
		constexpr auto class_name { std::define_static_string( std::meta::identifier_of( ^^T ) ) };
		const auto effective_count { std::min( static_cast< std::size_t >( argc ), maximumArgumentCount( ^^T ) ) };

		std::array< ConversionMatch, constructors.size() > ranks {};
		std::size_t index {};

		template for ( constexpr auto constructor : constructors )
		{
			auto& rank { ranks[ index++ ] };
			static constexpr auto parameters { std::define_static_array( std::meta::parameters_of( constructor ) ) };
			constexpr auto required { requiredArgumentCount( constructor ) };

			const bool arity_fits { effective_count >= required && effective_count <= parameters.size() };
			if ( !arity_fits ) continue;

			rank = ConversionMatch::exact;
			std::size_t parameter_index {};

			template for ( constexpr auto parameter : parameters )
			{
				using Argument = std::remove_cvref_t< typename[:std::meta::type_of( parameter ):] >;
				const JSValueConst value { parameter_index < effective_count ? args[ parameter_index ] : JS_UNDEFINED };

				rank = std::min( rank, matchFromJS< Argument >( ctx, value ) );
				if ( rank == ConversionMatch::none ) break;

				++parameter_index;
			}
		}

		const auto best { std::ranges::max( ranks ) };
		const auto best_count { std::ranges::count( ranks, best ) };
		const auto context { IDHANJSRuntime::fromContext( ctx )->sharedContext() };

		if ( best == ConversionMatch::none )
		{
			const auto message { std::format( "No matching constructor for {}", class_name ) };
			return std::unexpected { JSException::typeError( context, message.c_str() ) };
		}

		if ( best_count > 1 )
		{
			const auto message { std::format( "Ambiguous constructor call for {}", class_name ) };
			return std::unexpected { JSException::typeError( context, message.c_str() ) };
		}

		const auto selected { static_cast< std::size_t >( std::ranges::find( ranks, best ) - ranks.begin() ) };
		index = 0;

		template for ( constexpr auto constructor : constructors )
		{
			if ( index++ == selected ) return constructFromArgs< T, constructor >( ctx, argc, args );
		}

		std::unreachable();
	}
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
