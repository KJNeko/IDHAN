#pragma once

#include <expected>
#include <memory>
#include <meta>
#include <type_traits>
#include <utility>

#include "BindingClassID.hpp"
#include "BindingHandle.hpp"
#include "arguments.hpp"
#include "callback.hpp"
#include "construct.hpp"
#include "globalMethod.hpp"
#include "helpers.hpp"
#include "idhan/downloader/IDHANJSRuntime.hpp"
#include "idhan/downloader/handles/JSFunc.hpp"
#include "idhan/downloader/handles/JSObject.hpp"
#include "installMembers.hpp"
#include "invokeMethod.hpp"
#include "quickjs.h"
#include "symbols.hpp"
#include "traits.hpp"

namespace idhan::js
{

template < std::meta::info scope >
std::expected< void, JSException > installGlobalMethods( const std::shared_ptr< IDHANJSRuntime >& runtime )
{
	static_assert( std::meta::is_namespace( scope ), "Global methods must be installed from a namespace" );
	auto global_e { JSObject::global( runtime->sharedContext() ) };

	if ( !global_e.has_value() ) return std::unexpected { std::move( global_e.error() ) };

	auto& global { *global_e };

	template for ( constexpr auto member : getPublicMembers( scope ) )
	{
		static constexpr auto annotations { annotationsOf< globalMethod >( member ) };

		template for ( constexpr auto annotation : annotations )
		{
			static_assert( std::meta::is_function( member ), "globalMethod must annotate a function" );
			constexpr auto method { std::meta::extract< globalMethod >( annotation ) };
			constexpr auto required_count { requiredJSArgumentCount( member ) };
			auto method_e { global.defineMethod( method.m_name, invokeMethod< void, member >, required_count ) };

			if ( !method_e.has_value() ) return std::unexpected { std::move( method_e.error() ) };
		}
	}

	return {};
}

template < typename T >
std::expected< JSClassID, JSException > registerBindingClass(
	const std::shared_ptr< IDHANJSRuntime >& runtime,
	const char* name )
{
	const auto class_id { allocateBindingClassID< T >() };

	if ( runtime->isRegisteredClass( class_id ) ) return class_id;

	const JSClassDef definition {
		.class_name = name,
		.finalizer = deallocJSObject< T >,
		.gc_mark = markBinding< T >,
		.call = nullptr,
		.exotic = nullptr,
	};

	if ( runtime->newClass( class_id, &definition ) < 0 )
	{
		return std::unexpected { JSException { "Failed to register native JavaScript class" } };
	}

	return class_id;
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
std::expected< void, JSException > installClassBindings(
	const std::shared_ptr< IDHANJSRuntime >& runtime,
	JSCFunction* constructor_callback,
	int constructor_length = static_cast< int >( constructorLength( ^^T ) ) )
{
	static_assert( std::is_class_v< T >, "Class bindings must be installed from a class" );
	static_assert( !hasBindingBase( ^^T ), "JavaScript binding classes cannot inherit from other binding classes" );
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

	auto bindings_e { installPrototypeBindings< T >( prototype, constructor ) };

	if ( !bindings_e.has_value() ) return std::unexpected { std::move( bindings_e.error() ) };

	return exposeBindingConstructor( runtime, class_id, class_name, constructor, prototype );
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

template < typename T >
std::expected< void, JSException > tagPrototype( const std::shared_ptr< IDHANJSRuntime >& runtime )
{
	auto tag_e { wellKnownSymbol( runtime->sharedContext(), WellKnownSymbol::toStringTag ) };
	if ( !tag_e.has_value() ) return std::unexpected { std::move( tag_e.error() ) };

	auto prototype_e { runtime->getClassProto( BindingClassID< T >::class_id ) };
	if ( !prototype_e.has_value() ) return std::unexpected { std::move( prototype_e.error() ) };

	static constexpr auto name { std::define_static_string( std::meta::identifier_of( ^^T ) ) };
	return prototype_e->defineTag( tag_e->get(), name );
}

} // namespace idhan::js
