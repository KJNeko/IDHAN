#pragma once

#include <spdlog/spdlog.h>

#include <memory>
#include <meta>
#include <stdexcept>

#include "Method.hpp"
#include "GetSet.hpp"
#include "alloc.hpp"
#include "helpers.hpp"
#include "idhan/downloader/IDHANJSRuntime.hpp"
#include "idhan/downloader/JSReturn.hpp"
#include "invokeMethod.hpp"
#include "quickjs.h"

namespace idhan::js
{

consteval auto getMethodAnnotations( const std::meta::info info )
{
	return std::define_static_array( std::meta::annotations_of_with_type( info, ^^::idhan::js::Method ) );
}

consteval auto getSetterAnnotations( const std::meta::info info )
{
	return std::define_static_array( std::meta::annotations_of_with_type( info, ^^::idhan::js::Setter ) );
}

consteval auto getGetterAnnotations( const std::meta::info info )
{
	return std::define_static_array( std::meta::annotations_of_with_type( info, ^^::idhan::js::Getter ) );
}

constexpr auto prop_flag_base {
	JS_PROP_HAS_ENUMERABLE | JS_PROP_ENUMERABLE | JS_PROP_HAS_CONFIGURABLE | JS_PROP_CONFIGURABLE
};

template < typename T, std::meta::info member >
void installMethodBindings(
	const std::shared_ptr< IDHANJSRuntime >& ctx,
	const JSReturn& proto,
	const JSReturn& constructor )
{
	static constexpr auto annotations { getMethodAnnotations( member ) };

	template for ( constexpr auto annotation : annotations )
	{
		constexpr auto method { std::meta::extract< Method >( annotation ) };
		static_assert( std::meta::is_function( member ), "Method must be on a function" );
		constexpr auto required_count { requiredArgumentCount( member ) };

		JSReturn function {
			ctx->createFunction( method.m_name, invokeMethod< T, member >, static_cast< int >( required_count ) )
		};
		spdlog::info( "Created function for method {}", method.m_name );

		if constexpr ( std::meta::is_static_member( member ) )
		{
			if ( constructor.setProperty( method.m_name, function ) < 0 )
				throw std::runtime_error( "Failed to install method binding" );
		}
		else
		{
			if ( proto.setProperty( method.m_name, function ) < 0 )
				throw std::runtime_error( "Failed to install method binding" );
		}
	}
}

// Define only the supplied accessor, preserving an existing counterpart.
inline void defineBindingAccessor(
	const std::shared_ptr< IDHANJSRuntime >& ctx,
	const JSReturn& proto,
	const char* name,
	JSValueConst getter,
	JSValueConst setter,
	int accessor_flag )
{
	JSAtom atom { JS_NewAtom( ctx->context(), name ) };
	const int result { JS_DefineProperty(
		ctx->context(), proto.m_value, atom, JS_UNDEFINED, getter, setter, accessor_flag | prop_flag_base ) };
	JS_FreeAtom( ctx->context(), atom );

	if ( result <= 0 ) throw std::runtime_error( "Failed to define property" );
}

template < typename T, std::meta::info member >
void installGetterBindings( const std::shared_ptr< IDHANJSRuntime >& ctx, const JSReturn& proto )
{
	static constexpr auto annotations { getGetterAnnotations( member ) };

	template for ( constexpr auto annotation : annotations )
	{
		constexpr auto getter { std::meta::extract< Getter >( annotation ) };
		static_assert( std::meta::is_function( member ), "Getter must be on a function" );
		static_assert( std::meta::parameters_of( member ).empty(), "Getter must have no parameters" );

		JSReturn function { ctx->createFunction( getter.m_name, invokeMethod< T, member >, 0 ) };
		defineBindingAccessor( ctx, proto, getter.m_name, function.m_value, JS_UNDEFINED, JS_PROP_HAS_GET );
	}
}

template < typename T, std::meta::info member >
void installSetterBindings( const std::shared_ptr< IDHANJSRuntime >& ctx, const JSReturn& proto )
{
	static constexpr auto annotations { getSetterAnnotations( member ) };

	template for ( constexpr auto annotation : annotations )
	{
		constexpr auto setter { std::meta::extract< Setter >( annotation ) };
		static_assert( std::meta::is_function( member ), "Setter must be on a function" );
		static_assert( std::meta::parameters_of( member ).size() == 1, "Setter must have one parameter" );

		JSReturn function { ctx->createFunction( setter.m_name, invokeMethod< T, member >, 1 ) };
		defineBindingAccessor( ctx, proto, setter.m_name, JS_UNDEFINED, function.m_value, JS_PROP_HAS_SET );
	}
}

inline void exposeBindingConstructor(
	const std::shared_ptr< IDHANJSRuntime >& ctx,
	JSClassID class_id,
	const char* class_name,
	const JSReturn& constructor,
	const JSReturn& proto )
{
	if ( ctx->setConstructor( constructor, proto ) < 0 )
	{
		throw std::runtime_error( "Failed to set constructor in prototype" );
	}

	ctx->setClassProto( class_id, proto );
	auto global { ctx->getGlobalObject() };

	if ( global.setProperty( class_name, constructor ) < 0 )
	{
		throw std::runtime_error( "Failed to set constructor" );
	}
}

template < typename T >
void installBindingsFor( const std::shared_ptr< IDHANJSRuntime >& ctx )
{
	const auto class_name { std::define_static_string( std::meta::identifier_of( ^^T ) ) };
	const auto class_id { registerBindingClass< T >( ctx, class_name ) };

	JSReturn proto { ctx->newObject() };
	constexpr auto constructor_length { static_cast< int >( constructorLength< T >() ) };
	JSReturn constructor { ctx->createConstructor( class_name, allocJSObject< T >, constructor_length ) };

	template for ( constexpr auto member : getPublicMembers( ^^T ) )
	{
		installMethodBindings< T, member >( ctx, proto, constructor );
		installGetterBindings< T, member >( ctx, proto );
		installSetterBindings< T, member >( ctx, proto );
	}

	exposeBindingConstructor( ctx, class_id, class_name, constructor, proto );
}

} // namespace idhan::js
