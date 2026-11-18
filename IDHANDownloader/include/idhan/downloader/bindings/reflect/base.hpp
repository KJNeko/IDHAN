#pragma once

#include <spdlog/spdlog.h>

#include <memory>
#include <meta>
#include <mutex>
#include <stdexcept>

#include "Method.hpp"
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

template < typename T >
void installBindingsFor( const std::shared_ptr< IDHANJSRuntime >& ctx )
{
	constexpr auto type_info { ^^T };
	std::call_once( BindingClassID< T >::registration, []() { JS_NewClassID( &BindingClassID< T >::class_id ); } );
	const auto class_name { std::define_static_string( std::meta::identifier_of( ^^T ) ) };

	const auto class_id { BindingClassID< T >::class_id };

	// Check if the class has been registered
	if ( !ctx->isRegisteredClass( class_id ) )
	{
		spdlog::info( "Registering class {} as ID {}", class_name, class_id );

		const JSClassDef definition { .class_name = class_name, .finalizer = deallocJSObject< T > };

		if ( ctx->newClass( class_id, &definition ) < 0 )
		{
			throw std::runtime_error( "Failed to register native JS class" );
		}
	}

	JSReturn proto { ctx->newObject() };
	constexpr auto constructor_length { static_cast< int >( constructorLength< T >() ) };
	JSReturn constructor { ctx->createConstructor( class_name, allocJSObject< T >, constructor_length ) };

	template for ( constexpr auto member : getPublicMembers( type_info ) )
	{
		static constexpr auto method_annotations { std::define_static_array( getMethodAnnotations( member ) ) };
		if constexpr ( !method_annotations.empty() )
		{
			template for ( constexpr auto method_annotation : method_annotations )
			{
				constexpr auto method { std::meta::extract< idhan::js::Method >( method_annotation ) };
				static_assert( std::meta::is_function( member ), "Method must be on a function" );

				constexpr auto required_count { requiredArgumentCount( member ) };

				JSReturn function { ctx->createFunction(
					method.m_name, invokeMethod< T, member >, static_cast< int >( required_count ) ) };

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

		static constexpr auto getter_annotations { std::define_static_array( getGetterAnnotations( member ) ) };
		if constexpr ( !getter_annotations.empty() )
		{
			template for ( constexpr auto getter_annotation : getter_annotations )
			{
				constexpr auto getter { std::meta::extract< idhan::js::Getter >( getter_annotation ) };
				static_assert( std::meta::is_function( member ), "Getter must be on a function" );
				static_assert( std::meta::parameters_of( member ).empty(), "Getter must have no parameters" );

				JSReturn func { ctx->createFunction( getter.m_name, invokeMethod< T, member >, 0 ) };

				constexpr auto property_name { getter.m_name };

				JSAtom atom { JS_NewAtom( ctx->context(), property_name ) };

				const int result { JS_DefineProperty(
					ctx->context(),
					proto.m_value,
					atom,
					JS_UNDEFINED,
					func.m_value,
					JS_UNDEFINED,
					JS_PROP_HAS_GET | prop_flag_base ) };

				JS_FreeAtom( ctx->context(), atom );

				if ( result <= 0 ) throw std::runtime_error( "Failed to define property" );
			}
		}

		static constexpr auto setter_annotations { std::define_static_array( getSetterAnnotations( member ) ) };
		if constexpr ( !setter_annotations.empty() )
		{
			template for ( constexpr auto setter_annotation : setter_annotations )
			{
				constexpr auto setter { std::meta::extract< idhan::js::Setter >( setter_annotation ) };
				static_assert( std::meta::is_function( member ), "Setter must be on a function" );
				static_assert( std::meta::parameters_of( member ).size() == 1, "Setter must have one parameter" );

				JSReturn func { ctx->createFunction( setter.m_name, invokeMethod< T, member >, 1 ) };

				constexpr auto property_name { setter.m_name };

				JSAtom atom { JS_NewAtom( ctx->context(), property_name ) };

				const int result { JS_DefineProperty(
					ctx->context(),
					proto.m_value,
					atom,
					JS_UNDEFINED,
					JS_UNDEFINED,
					func.m_value,
					JS_PROP_HAS_SET | prop_flag_base ) };

				JS_FreeAtom( ctx->context(), atom );

				if ( result <= 0 ) throw std::runtime_error( "Failed to define property" );
			}
		}
	}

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

} // namespace idhan::js
