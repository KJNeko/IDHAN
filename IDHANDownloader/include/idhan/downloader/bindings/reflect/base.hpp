#pragma once

#include <memory>
#include <meta>
#include <stdexcept>

#include "Method.hpp"
#include "RawMethod.hpp"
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

template < std::meta::info member >
void installRawMethodBindings( const std::shared_ptr< IDHANJSRuntime >& runtime, const JSReturn& proto )
{
	static constexpr auto annotations {
		std::define_static_array( std::meta::annotations_of_with_type( member, ^^RawMethod ) )
	};

	template for ( constexpr auto annotation : annotations )
	{
		constexpr auto method { std::meta::extract< RawMethod >( annotation ) };
		static_assert( std::meta::is_function( member ), "RawMethod must be on a function" );
		static_assert( std::meta::is_static_member( member ), "RawMethod must be static" );
		runtime->defineMethod( proto, method.m_name, checkedBindingCallback< &[:member:] >, method.m_argument_count );
	}
}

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

		if constexpr ( std::meta::is_static_member( member ) )
		{
			ctx->defineMethod(
				constructor, method.m_name, invokeMethod< T, member >, static_cast< int >( required_count ) );
		}
		else
		{
			ctx->defineMethod( proto, method.m_name, invokeMethod< T, member >, static_cast< int >( required_count ) );
		}
	}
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

		auto function { ctx->createFunction( getter.m_name, invokeMethod< T, member >, 0 ) };
		ctx->defineGetter( proto, getter.m_name, function );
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

		auto function { ctx->createFunction( setter.m_name, invokeMethod< T, member >, 1 ) };
		ctx->defineSetter( proto, setter.m_name, function );
	}
}

inline void exposeBindingConstructor(
	const std::shared_ptr< IDHANJSRuntime >& ctx,
	JSClassID class_id,
	const char* class_name,
	const JSReturn& constructor,
	const JSReturn& proto )
{
	ctx->setConstructor( constructor, proto );
	ctx->setClassProto( class_id, proto );
	auto global { ctx->getGlobalObject() };

	ctx->defineProperty( global, class_name, constructor );
}

// Omit the constructor only for bindings without reflected static Method members.
template < typename T >
void installPrototypeBindings(
	const std::shared_ptr< IDHANJSRuntime >& ctx,
	const JSReturn& proto,
	const JSReturn& constructor = JSReturn {} )
{
	template for ( constexpr auto member : getPublicMembers( ^^T ) )
	{
		installMethodBindings< T, member >( ctx, proto, constructor );
		installRawMethodBindings< member >( ctx, proto );
		installGetterBindings< T, member >( ctx, proto );
		installSetterBindings< T, member >( ctx, proto );
	}
}

template < typename T >
void installBindingsFor(
	const std::shared_ptr< IDHANJSRuntime >& ctx,
	JSCFunction* constructor_callback = allocJSObject< T >,
	int constructor_length = static_cast< int >( constructorLength< T >() ) )
{
	const auto class_name { std::define_static_string( std::meta::identifier_of( ^^T ) ) };
	const auto class_id { registerBindingClass< T >( ctx, class_name ) };

	auto proto { ctx->newObject() };
	auto constructor { ctx->createConstructor( class_name, constructor_callback, constructor_length ) };

	installPrototypeBindings< T >( ctx, proto, constructor );

	exposeBindingConstructor( ctx, class_id, class_name, constructor, proto );
}

} // namespace idhan::js
