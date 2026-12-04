#pragma once

#include <algorithm>
#include <concepts>
#include <cstddef>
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

consteval bool hasDuplicateMethodNames( const std::meta::info type )
{
	std::vector< std::string_view > names;
	std::vector< WellKnownSymbol > symbols;

	for ( const auto member : getPublicMembers( type ) )
	{
		for ( const auto annotation : annotationsOf< Method >( member ) )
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

consteval bool isConstructorMethod( const std::meta::info member )
{
	return std::meta::is_static_member( member ) && methodReceiverParameterCount( member ) == 0;
}

consteval bool hasConstructorMethods( const std::meta::info type )
{
	for ( const auto member : getPublicMembers( type ) )
	{
		if ( hasAnnotation< Method >( member ) && isConstructorMethod( member ) ) return true;
	}

	return false;
}

template < typename T, std::meta::info member >
std::expected< void, JSException > installMethodBindings( const JSObject& proto, const JSObject& constructor )
{
	static constexpr auto annotations { annotationsOf< Method >( member ) };

	template for ( constexpr auto annotation : annotations )
	{
		static_assert( std::meta::is_function( member ), "Method must be on a function" );
		constexpr auto method { std::meta::extract< Method >( annotation ) };
		constexpr auto required_count { requiredArgumentCount( member ) - methodReceiverParameterCount( member ) };

		const JSObject& target { isConstructorMethod( member ) ? constructor : proto };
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

template < typename T, std::meta::info member, typename Accessor >
std::expected< void, JSException > installAccessorBindings( const JSObject& proto )
{
	static constexpr auto annotations { annotationsOf< Accessor >( member ) };
	constexpr bool is_getter { std::same_as< Accessor, Getter > };
	constexpr std::size_t parameter_count { is_getter ? 0 : 1 };

	template for ( constexpr auto annotation : annotations )
	{
		constexpr auto accessor { std::meta::extract< Accessor >( annotation ) };
		JSCFunction* callback {};

		if constexpr ( std::meta::is_function( member ) )
		{
			static_assert(
				std::meta::parameters_of( member ).size() == parameter_count,
				"Getter functions take no parameters and setter functions take one" );
			callback = invokeMethod< T, member >;
		}
		else if constexpr ( std::meta::is_nonstatic_data_member( member ) && is_getter )
		{
			callback = invokeGenericGetMember< T, member >;
		}
		else if constexpr ( std::meta::is_nonstatic_data_member( member ) )
		{
			callback = invokeGenericSetMember< T, member >;
		}
		else
		{
			static_assert( false, "Getter and Setter must be on a function or nonstatic data member" );
		}

		auto function_e {
			JSFunc::create( proto.context(), accessor.m_name, callback, static_cast< int >( parameter_count ) )
		};
		if ( !function_e ) return std::unexpected { std::move( function_e.error() ) };

		auto defined_e { is_getter ? proto.defineGetter( accessor.m_name, *function_e ) :
		                             proto.defineSetter( accessor.m_name, *function_e ) };
		if ( !defined_e ) return std::unexpected { std::move( defined_e.error() ) };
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

template < typename T >
std::expected< void, JSException > installPrototypeBindings( const JSObject& proto, const JSObject& constructor )
{
	static_assert( !hasDuplicateMethodNames( ^^T ), "JavaScript method names must be unique within a class" );

	template for ( constexpr auto member : getPublicMembers( ^^T ) )
	{
		auto methods_e { installMethodBindings< T, member >( proto, constructor ) };
		if ( !methods_e.has_value() ) return std::unexpected { std::move( methods_e.error() ) };

		auto getters_e { installAccessorBindings< T, member, Getter >( proto ) };
		if ( !getters_e.has_value() ) return std::unexpected { std::move( getters_e.error() ) };

		auto setters_e { installAccessorBindings< T, member, Setter >( proto ) };
		if ( !setters_e.has_value() ) return std::unexpected { std::move( setters_e.error() ) };
	}

	return {};
}

template < typename T >
std::expected< void, JSException > installPrototypeBindings( const JSObject& proto )
{
	static_assert( !hasConstructorMethods( ^^T ), "Static JavaScript methods require a class constructor" );

	return installPrototypeBindings< T >( proto, proto );
}

template < typename T >
std::expected< void, JSException > installPrototypeClass(
	const std::shared_ptr< IDHANJSRuntime >& runtime,
	const char* name,
	const JSObject& prototype )
{
	auto class_id_e { registerBindingClass< T >( runtime, name ) };
	if ( !class_id_e.has_value() ) return std::unexpected { std::move( class_id_e.error() ) };

	auto bindings_e { installPrototypeBindings< T >( prototype ) };
	if ( !bindings_e.has_value() ) return std::unexpected { std::move( bindings_e.error() ) };

	return runtime->setClassProto( *class_id_e, prototype );
}

template < typename T >
std::expected< void, JSException > installPrototypeClass(
	const std::shared_ptr< IDHANJSRuntime >& runtime,
	const char* name )
{
	auto prototype_e { JSObject::create( runtime->sharedContext() ) };
	if ( !prototype_e.has_value() ) return std::unexpected { std::move( prototype_e.error() ) };

	return installPrototypeClass< T >( runtime, name, *prototype_e );
}

} // namespace idhan::js
