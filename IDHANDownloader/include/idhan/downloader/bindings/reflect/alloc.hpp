#pragma once

#include <exception>
#include <expected>
#include <memory>
#include <mutex>
#include <new>

#include "helpers.hpp"
#include "idhan/downloader/bindings/conversions/canConvert.hpp"
#include "idhan/downloader/bindings/conversions/convertTo.hpp"
#include "quickjs.h"

namespace idhan::js
{

template < typename T >
struct BindingClassID
{
	inline static JSClassID class_id {};
	inline static std::once_flag registration {};
};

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

	if ( argument_count < static_cast< int >( parameters.size() ) )
	{
		return std::unexpected(
			JS_ThrowTypeError( ctx, "Expected %d args, got %d", parameters.size(), argument_count ) );
	}

	if constexpr ( ParamIndex == parameters.size() )
	{
		return std::make_unique< T >( std::forward< Converted >( converted )... );
	}
	else
	{
		using Argument = std::remove_cvref_t< typename[:std::meta::type_of( parameters[ ParamIndex ] ):] >;

		auto argument_e { convertTo< Argument >( ctx, arguments[ ParamIndex ] ) };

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
	if ( argc == 0 )
	{
		if constexpr ( std::is_default_constructible_v< T > )
		{
			return std::make_unique< T >();
		}
		else
		{
			return std::unexpected(
				JS_ThrowTypeError( ctx, "Cannot construct %s without default constructor", typeid( T ).name() ) );
		}
	}

	// get ctor list
	static constexpr auto members { getPublicMembers( ^^T ) };

	template for ( constexpr auto member : members )
	{
		static constexpr auto parameters { std::define_static_array( std::meta::parameters_of( member ) ) };
		constexpr bool is_copy_ctor { std::meta::is_copy_constructor( member ) };
		constexpr bool is_move_ctor { std::meta::is_move_constructor( member ) };
		constexpr bool is_pure_ctor { std::meta::is_constructor( member ) && !is_copy_ctor && !is_move_ctor };
		constexpr bool has_parameters { !parameters.empty() };
		if constexpr ( is_pure_ctor && has_parameters )
		{
			if ( parameters.size() != argc ) continue;

			std::size_t param_idx { 0 };

			template for ( constexpr auto parameter : parameters )
			{
				using ArgType = std::remove_cvref_t< typename[:std::meta::type_of( parameter ):] >;
				// Check if we can convert the JS type to the type we are expecting.
				if ( !canConvert< ArgType >( args + param_idx ) ) break;

				param_idx++;
			}

			if ( param_idx == parameters.size() )
			{
				return allocJSObjectConverted< T, member >( ctx, argc, args );
			}
		}
	}

	return std::unexpected(
		JS_ThrowTypeError( ctx, "Cannot construct %s without default constructor", typeid( T ).name() ) );
}

template < typename T >
JSValue allocJSObject( JSContext* ctx, JSValueConst new_target, int argument_count, JSValueConst* args )
{
	try
	{
		std::expected< std::unique_ptr< T >, JSValue > instance_e { createFromArgs< T >( ctx, argument_count, args ) };

		if ( !instance_e ) return instance_e.error();

		std::unique_ptr< T >& instance { instance_e.value() };

		const JSValue proto { JS_GetPropertyStr( ctx, new_target, "prototype" ) };

		if ( JS_IsException( proto ) ) return JS_EXCEPTION;

		const JSValue object { JS_NewObjectProtoClass( ctx, proto, BindingClassID< T >::class_id ) };

		JS_FreeValue( ctx, proto );

		if ( JS_IsException( object ) ) return object;

		JS_SetOpaque( object, instance.release() );

		return object;
	}
	catch ( std::bad_alloc& )
	{
		return JS_ThrowOutOfMemory( ctx );
	}
	catch ( std::invalid_argument& error )
	{
		return JS_ThrowTypeError( ctx, "%s", error.what() );
	}
	catch ( std::exception& error )
	{
		return JS_ThrowInternalError( ctx, "%s", error.what() );
	}
	catch ( ... )
	{
		return JS_ThrowInternalError( ctx, "Unknown error" );
	}
}

} // namespace idhan::js
