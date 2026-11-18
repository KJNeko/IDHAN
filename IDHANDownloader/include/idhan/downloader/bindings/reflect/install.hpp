#pragma once

#include <memory>
#include <meta>
#include <type_traits>

#include "base.hpp"
#include "globalMethod.hpp"
#include "helpers.hpp"
#include "idhan/downloader/IDHANJSRuntime.hpp"
#include "invokeMethod.hpp"

namespace idhan::js
{

// Register annotated free functions declared directly in the reflected namespace.
template < std::meta::info scope >
void installGlobalMethods( const std::shared_ptr< IDHANJSRuntime >& runtime )
{
	static_assert( std::meta::is_namespace( scope ), "Global methods must be installed from a namespace" );
	auto global { runtime->getGlobalObject() };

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
			runtime->defineMethod(
				global, method.m_name, invokeMethod< void, member >, static_cast< int >( required_count ) );
		}
	}
}

template < typename T >
void installClassBindings(
	const std::shared_ptr< IDHANJSRuntime >& runtime,
	JSCFunction* constructor_callback = allocJSObject< T >,
	int constructor_length = static_cast< int >( constructorLength< T >() ) )
{
	static_assert( std::is_class_v< T >, "Class bindings must be installed from a class" );
	const auto class_name { std::define_static_string( std::meta::identifier_of( ^^T ) ) };
	const auto class_id { registerBindingClass< T >( runtime, class_name ) };

	auto prototype { runtime->newObject() };
	auto constructor { runtime->createConstructor( class_name, constructor_callback, constructor_length ) };

	installPrototypeBindings< T >( runtime, prototype, constructor );
	exposeBindingConstructor( runtime, class_id, class_name, constructor, prototype );
}

} // namespace idhan::js
