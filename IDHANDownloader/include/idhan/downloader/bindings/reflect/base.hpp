#pragma once

#include <algorithm>
#include <memory>
#include <meta>
#include <stdexcept>
#include <string_view>
#include <vector>

#include "GetSet.hpp"
#include "Method.hpp"
#include "alloc.hpp"
#include "helpers.hpp"
#include "idhan/downloader/IDHANJSRuntime.hpp"
#include "idhan/downloader/handles/JSFunc.hpp"
#include "invokeMethod.hpp"
#include "quickjs.h"
#include "symbols.hpp"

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

consteval bool hasDuplicateMethodNames( const std::meta::info type )
{
	std::vector< std::string_view > names;
	std::vector< WellKnownSymbol > symbols;

	for ( const auto member : getPublicMembers( type ) )
	{
		for ( const auto annotation : getMethodAnnotations( member ) )
		{
			const auto method { std::meta::extract< Method >( annotation ) };
			const std::string_view name { method.m_name };

			if ( method.m_named )
			{
				if ( std::ranges::contains( names, name ) ) return true;

				names.push_back( name );
			}

			if ( method.m_symbol != WellKnownSymbol::none )
			{
				if ( std::ranges::contains( symbols, method.m_symbol ) ) return true;

				symbols.push_back( method.m_symbol );
			}
		}
	}

	return false;
}

consteval bool hasStaticMethodBindingsWithoutReceiver( const std::meta::info type )
{
	for ( const auto member : getPublicMembers( type ) )
	{
		if ( std::meta::annotations_of_with_type( member, ^^Method ).empty() ) continue;

		if ( std::meta::is_static_member( member ) && methodReceiverParameterCount( member ) == 0 ) return true;
	}

	return false;
}

template < typename T, std::meta::info member >
std::expected< void, JSException > installMethodBindings( const JSObject& proto, const JSFunc* constructor )
{
	static constexpr auto annotations { getMethodAnnotations( member ) };

	template for ( constexpr auto annotation : annotations )
	{
		constexpr auto method { std::meta::extract< Method >( annotation ) };
		static_assert( std::meta::is_function( member ), "Method must be on a function" );
		constexpr auto receiver_count { methodReceiverParameterCount( member ) };
		constexpr auto required_count { requiredArgumentCount( member ) - receiver_count };

		constexpr bool static_method { std::meta::is_static_member( member ) && receiver_count == 0 };
		if constexpr ( static_method )
		{
			if ( constructor == nullptr )
				return std::unexpected { JSException { "Static binding method requires a constructor" } };
		}

		const JSObject& target { static_method ? *constructor : proto };
		auto function_e { JSFunc::create(
			target.context(), method.m_name, invokeMethod< T, member >, static_cast< int >( required_count ) ) };
		if ( !function_e ) return std::unexpected { std::move( function_e.error() ) };

		if constexpr ( method.m_named )
		{
			auto defined_e { target.defineProperty( method.m_name, *function_e ) };
			if ( !defined_e ) return std::unexpected { std::move( defined_e.error() ) };
		}

		if constexpr ( method.m_symbol != WellKnownSymbol::none )
		{
			auto symbol_e { wellKnownSymbol( target.context(), method.m_symbol ) };
			if ( !symbol_e ) return std::unexpected { std::move( symbol_e.error() ) };

			auto defined_e {
				target.defineProperty( symbol_e->get(), *function_e, JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE )
			};
			if ( !defined_e ) return std::unexpected { std::move( defined_e.error() ) };
		}
	}

	return {};
}

template < typename T, std::meta::info member >
std::expected< void, JSException > installGetterBindings( const JSObject& proto )
{
	static constexpr auto annotations { getGetterAnnotations( member ) };

	template for ( constexpr auto annotation : annotations )
	{
		constexpr auto getter { std::meta::extract< Getter >( annotation ) };

		if constexpr ( std::meta::is_function( member ) )
		{
			// if getter is on a function we'll treat that as the get method for the value
			static_assert( std::meta::parameters_of( member ).empty(), "Getter must have no parameters" );
			auto function_e { JSFunc::create( proto.context(), getter.m_name, invokeMethod< T, member >, 0 ) };

			if ( !function_e.has_value() ) return std::unexpected { std::move( function_e.error() ) };

			auto& function { *function_e };
			auto getter_result_e { proto.defineGetter( getter.m_name, function ) };

			if ( !getter_result_e.has_value() ) return std::unexpected { std::move( getter_result_e.error() ) };
		}
		else if constexpr ( std::meta::is_nonstatic_data_member( member ) )
		{
			// if getter is on a data member then we need to use a conversion generic function

			auto function_e {
				JSFunc::create( proto.context(), getter.m_name, invokeGenericGetMember< T, member >, 0 )
			};

			if ( !function_e.has_value() ) return std::unexpected { std::move( function_e.error() ) };

			auto& function { *function_e };

			auto getter_result_e { proto.defineGetter( getter.m_name, function ) };

			if ( !getter_result_e.has_value() ) return std::unexpected { std::move( getter_result_e.error() ) };
		}
		else
		{
			static_assert( false, "Getter must be on a function or nonstatic data member" );
		}
	}

	return {};
}

template < typename T, std::meta::info member >
std::expected< void, JSException > installSetterBindings( const JSObject& proto )
{
	static constexpr auto annotations { getSetterAnnotations( member ) };

	template for ( constexpr auto annotation : annotations )
	{
		constexpr auto setter { std::meta::extract< Setter >( annotation ) };
		if constexpr ( std::meta::is_function( member ) )
		{
			static_assert( std::meta::parameters_of( member ).size() == 1, "Setter must have one parameter" );

			auto function_e { JSFunc::create( proto.context(), setter.m_name, invokeMethod< T, member >, 1 ) };

			if ( !function_e.has_value() ) return std::unexpected { std::move( function_e.error() ) };

			auto& function { *function_e };
			auto setter_result_e { proto.defineSetter( setter.m_name, function ) };

			if ( !setter_result_e.has_value() ) return std::unexpected { std::move( setter_result_e.error() ) };
		}
		else if constexpr ( std::meta::is_nonstatic_data_member( member ) )
		{
			auto function_e {
				JSFunc::create( proto.context(), setter.m_name, invokeGenericSetMember< T, member >, 1 )
			};

			if ( !function_e.has_value() ) return std::unexpected { std::move( function_e.error() ) };

			auto& function { *function_e };

			auto setter_result_e { proto.defineSetter( setter.m_name, function ) };

			if ( !setter_result_e.has_value() ) return std::unexpected { std::move( setter_result_e.error() ) };
		}
		else
		{
			static_assert( false, "Setter must be on a function or nonstatic data member" );
		}
	}

	return {};
}

inline std::expected< void, JSException > exposeBindingConstructor(
	const std::shared_ptr< IDHANJSRuntime >& ctx,
	JSClassID class_id,
	const char* class_name,
	const JSFunc& constructor,
	const JSObject& proto )
{
	auto link_e { constructor.setConstructor( proto ) };

	if ( !link_e.has_value() ) return std::unexpected { std::move( link_e.error() ) };
	auto class_proto_e { ctx->setClassProto( class_id, proto ) };

	if ( !class_proto_e.has_value() ) return std::unexpected { std::move( class_proto_e.error() ) };
	auto global_e { JSObject::global( ctx->sharedContext() ) };

	if ( !global_e.has_value() ) return std::unexpected { std::move( global_e.error() ) };

	auto& global { *global_e };

	return global.defineProperty( class_name, constructor );
}

// Omit the constructor only for bindings without static methods exposed on the constructor.
template < typename T, bool HasConstructor = false >
std::expected< void, JSException > installPrototypeBindings(
	const JSObject& proto,
	const JSFunc* constructor = nullptr )
{
	static_assert( !hasDuplicateMethodNames( ^^T ), "JavaScript method names must be unique within a class" );
	static_assert(
		HasConstructor || !hasStaticMethodBindingsWithoutReceiver( ^^T ),
		"Static JavaScript methods require a class constructor" );

	template for ( constexpr auto member : getPublicMembers( ^^T ) )
	{
		auto methods_e { installMethodBindings< T, member >( proto, constructor ) };

		if ( !methods_e.has_value() ) return std::unexpected { std::move( methods_e.error() ) };
		auto getters_e { installGetterBindings< T, member >( proto ) };

		if ( !getters_e.has_value() ) return std::unexpected { std::move( getters_e.error() ) };
		auto setters_e { installSetterBindings< T, member >( proto ) };

		if ( !setters_e.has_value() ) return std::unexpected { std::move( setters_e.error() ) };
	}

	return {};
}

} // namespace idhan::js
