#pragma once

#include <memory>
#include <meta>
#include <type_traits>

#include "base.hpp"
#include "globalMethod.hpp"
#include "helpers.hpp"
#include "idhan/downloader/IDHANJSRuntime.hpp"
#include "invokeMethod.hpp"
#include "traits.hpp"

namespace idhan::js
{

// Register annotated free functions declared directly in the reflected namespace.
template < std::meta::info scope >
std::expected< void, JSException > installGlobalMethods( const std::shared_ptr< IDHANJSRuntime >& runtime )
{
	static_assert( std::meta::is_namespace( scope ), "Global methods must be installed from a namespace" );
	auto global_e { JSObject::global( runtime->sharedContext() ) };

	if ( !global_e.has_value() ) return std::unexpected { std::move( global_e.error() ) };

	auto& global { *global_e };

	template for ( constexpr auto member : getPublicMembers( scope ) )
	{
		static constexpr auto annotations {
			std::define_static_array( std::meta::annotations_of_with_type( member, ^^globalMethod ) )
		};

		template for ( constexpr auto annotation : annotations )
		{
			static_assert( std::meta::is_function( member ), "globalMethod must annotate a function" );
			constexpr auto method { std::meta::extract< globalMethod >( annotation ) };
			constexpr auto required_count { requiredArgumentCount( member ) };
			auto method_e {
				global.defineMethod( method.m_name, invokeMethod< void, member >, static_cast< int >( required_count ) )
			};

			if ( !method_e.has_value() ) return std::unexpected { std::move( method_e.error() ) };
		}
	}

	return {};
}

template < typename T >
std::expected< void, JSException > installClassBindings(
	const std::shared_ptr< IDHANJSRuntime >& runtime,
	JSCFunction* constructor_callback,
	int constructor_length = static_cast< int >( constructorLength< T >() ) )
{
	static_assert( std::is_class_v< T >, "Class bindings must be installed from a class" );
	const auto class_name { std::define_static_string( std::meta::identifier_of( ^^T ) ) };
	auto class_id_e { registerBindingClass< T >( runtime, class_name ) };

	if ( !class_id_e.has_value() ) return std::unexpected { std::move( class_id_e.error() ) };

	const auto& class_id { *class_id_e };

	auto prototype_e { JSObject::create( runtime->sharedContext() ) };

	if ( !prototype_e.has_value() ) return std::unexpected { std::move( prototype_e.error() ) };

	auto& prototype { *prototype_e };
	auto constructor_e {
		JSFunc::createConstructor( runtime->sharedContext(), class_name, constructor_callback, constructor_length )
	};

	if ( !constructor_e.has_value() ) return std::unexpected { std::move( constructor_e.error() ) };

	auto& constructor { *constructor_e };

	auto bindings_e { installPrototypeBindings< T >( prototype, &constructor ) };

	if ( !bindings_e.has_value() ) return std::unexpected { std::move( bindings_e.error() ) };

	static constexpr auto bases { getBindingBases( ^^T ) };
	static_assert( bases.size() <= 1, "A JavaScript binding can have only one base class" );

	if constexpr ( !bases.empty() )
	{
		using Base = typename[:bases.front():];
		static_assert( std::is_convertible_v< T*, Base* >, "The binding base must be public and unambiguous" );

		JSContext* ctx { runtime->context() };

		if ( !isInstalledBindingClass< Base >( ctx ) )
		{
			return std::unexpected { JSException { "Install the JavaScript base class before its derived class" } };
		}

		auto base_proto_e { runtime->getClassProto( BindingClassID< Base >::class_id ) };

		if ( !base_proto_e.has_value() ) return std::unexpected { std::move( base_proto_e.error() ) };

		const auto& base_proto { *base_proto_e };
		auto base_constructor_e { base_proto.getProperty( "constructor" ) };

		if ( !base_constructor_e.has_value() ) return std::unexpected { std::move( base_constructor_e.error() ) };

		const auto& base_constructor { *base_constructor_e };
		const int prototype_result { JS_SetPrototype( ctx, prototype.get(), base_proto.get() ) };

		if ( prototype_result < 0 ) return std::unexpected { JSException::take( runtime->sharedContext() ) };

		const int constructor_result { JS_SetPrototype( ctx, constructor.get(), base_constructor.get() ) };

		if ( constructor_result < 0 ) return std::unexpected { JSException::take( runtime->sharedContext() ) };
	}

	auto exposed_e { exposeBindingConstructor( runtime, class_id, class_name, constructor, prototype ) };

	if ( !exposed_e.has_value() ) return std::unexpected { std::move( exposed_e.error() ) };

	return {};
}

template < typename T >
std::expected< void, JSException > installClassBindings( const std::shared_ptr< IDHANJSRuntime >& runtime )
{
	if constexpr ( getConstructorBindings( ^^T ).empty() )
	{
		return installClassBindings< T >( runtime, illegalConstructor, 0 );
	}
	else
	{
		return installClassBindings< T >( runtime, allocJSObject< T > );
	}
}

} // namespace idhan::js
