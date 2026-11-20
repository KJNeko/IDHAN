#pragma once

#include <memory>
#include <meta>
#include <stdexcept>

#include "GetSet.hpp"
#include "Method.hpp"
#include "RawMethod.hpp"
#include "alloc.hpp"
#include "helpers.hpp"
#include "idhan/downloader/IDHANJSRuntime.hpp"
#include "idhan/downloader/handles/JSReturn.hpp"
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

		if constexpr ( std::meta::is_function( member ) )
		{
			// if getter is on a function we'll treat that as the get method for the value
			static_assert( std::meta::parameters_of( member ).empty(), "Getter must have no parameters" );
			auto function { ctx->createFunction( getter.m_name, invokeMethod< T, member >, 0 ) };
			ctx->defineGetter( proto, getter.m_name, function );
		}
		else if constexpr ( std::meta::is_nonstatic_data_member( member ) )
		{
			// if getter is on a data member then we need to use a conversion generic function

			auto function { ctx->createFunction( getter.m_name, invokeGenericGetMember< T, member >, 0 ) };

			ctx->defineGetter( proto, getter.m_name, function );
		}
		else
		{
			static_assert( false, "Getter must be on a function or nonstatic data member" );
		}
	}
}

template < typename T, std::meta::info member >
void installSetterBindings( const std::shared_ptr< IDHANJSRuntime >& ctx, const JSReturn& proto )
{
	static constexpr auto annotations { getSetterAnnotations( member ) };

	template for ( constexpr auto annotation : annotations )
	{
		constexpr auto setter { std::meta::extract< Setter >( annotation ) };
		if constexpr ( std::meta::is_function( member ) )
		{
			static_assert( std::meta::parameters_of( member ).size() == 1, "Setter must have one parameter" );

			auto function { ctx->createFunction( setter.m_name, invokeMethod< T, member >, 1 ) };
			ctx->defineSetter( proto, setter.m_name, function );
		}
		else if constexpr ( std::meta::is_nonstatic_data_member( member ) )
		{
			auto function { ctx->createFunction( setter.m_name, invokeGenericSetMember< T, member >, 1 ) };

			ctx->defineSetter( proto, setter.m_name, function );
		}
		else
		{
			static_assert( false, "Setter must be on a function or nonstatic data member" );
		}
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

} // namespace idhan::js
