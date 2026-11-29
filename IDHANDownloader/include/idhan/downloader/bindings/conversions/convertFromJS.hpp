#pragma once
#include <cmath>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <expected>
#include <meta>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "idhan/downloader/IDHANJSRuntime.hpp"
#include "idhan/downloader/bindings/conversions/canConvert.hpp"
#include "idhan/downloader/bindings/reflect/BindingHandle.hpp"
#include "idhan/downloader/bindings/reflect/traits.hpp"
#include "idhan/downloader/handles/JSArray.hpp"
#include "idhan/downloader/handles/JSFunc.hpp"
#include "quickjs.h"

namespace idhan::js
{

template < typename T >
consteval std::string_view missingConverterMessage()
{
	std::string message { "No c++ converter converter registered for " };
	message += std::meta::display_string_of( ^^T );

	return std::string_view { std::define_static_string( message ) };
}

template < typename T >
std::expected< T, JSException > convertFromJS( JSContext* ctx, JSValueConst value )
{
	using CleanT = std::remove_cvref_t< T >;

	if constexpr ( std::same_as< CleanT, bool > )
	{
		if ( !JS_IsBool( value ) )
		{
			JS_ThrowTypeError( ctx, "Expected boolean." );
			return std::unexpected { JSException::take( IDHANJSRuntime::fromContext( ctx )->sharedContext() ) };
		}

		return JS_ToBool( ctx, value ) != 0;
	}
	else if constexpr ( std::integral< CleanT > )
	{
		if ( !JS_IsNumber( value ) )
		{
			JS_ThrowTypeError( ctx, "Expected number." );
			return std::unexpected { JSException::take( IDHANJSRuntime::fromContext( ctx )->sharedContext() ) };
		}

		double number {};

		if ( JS_ToFloat64( ctx, &number, value ) < 0 )
			return std::unexpected { JSException::take( IDHANJSRuntime::fromContext( ctx )->sharedContext() ) };

		if ( !isValidIntegralNumber< CleanT >( number ) )
		{
			JS_ThrowTypeError( ctx, "Expected an integer within the target type's range." );
			return std::unexpected { JSException::take( IDHANJSRuntime::fromContext( ctx )->sharedContext() ) };
		}

		return static_cast< CleanT >( number );
	}
	else if constexpr ( std::floating_point< CleanT > )
	{
		if ( !JS_IsNumber( value ) )
		{
			JS_ThrowTypeError( ctx, "Expected number." );
			return std::unexpected { JSException::take( IDHANJSRuntime::fromContext( ctx )->sharedContext() ) };
		}

		double number {};
		if ( JS_ToFloat64( ctx, &number, value ) < 0 )
			return std::unexpected { JSException::take( IDHANJSRuntime::fromContext( ctx )->sharedContext() ) };

		return static_cast< CleanT >( number );
	}
	else if constexpr ( std::same_as< CleanT, std::string > )
	{
		return JSValueHandle::duplicateOf( ctx, value ).toString();
	}
	else if constexpr ( isSpecializationOf( ^^CleanT, ^^std::optional ) )
	{
		using Element = typename CleanT::value_type;

		if ( JS_IsUndefined( value ) ) return CleanT {};

		auto converted_e { convertFromJS< Element >( ctx, value ) };
		if ( !converted_e.has_value() ) return std::unexpected { std::move( converted_e.error() ) };

		return CleanT { std::move( *converted_e ) };
	}
	else if constexpr ( isSpecializationOf( ^^CleanT, ^^std::vector ) )
	{
		using Element = typename CleanT::value_type;
		auto array_e { JSArray::fromValue( JSValueHandle::duplicateOf( ctx, value ) ) };

		if ( !array_e.has_value() ) return std::unexpected { std::move( array_e.error() ) };

		auto& array { *array_e };
		auto length_e { array.getProperty( "length" ) };
		if ( !length_e.has_value() ) return std::unexpected { std::move( length_e.error() ) };

		std::uint32_t length {};
		if ( JS_ToUint32( ctx, &length, length_e->get() ) < 0 )
			return std::unexpected { JSException::take( IDHANJSRuntime::fromContext( ctx )->sharedContext() ) };

		CleanT converted;
		converted.reserve( length );

		for ( std::uint32_t index {}; index < length; ++index )
		{
			auto value_e { array.getElement( index ) };
			if ( !value_e.has_value() ) return std::unexpected { std::move( value_e.error() ) };

			auto element_e { convertFromJS< Element >( ctx, value_e->get() ) };
			if ( !element_e.has_value() ) return std::unexpected { std::move( element_e.error() ) };

			converted.push_back( std::move( *element_e ) );
		}

		return converted;
	}
	else if constexpr ( std::same_as< CleanT, JSFunc > )
	{
		return JSFunc::fromValue( JSValueHandle::duplicateOf( ctx, value ) );
	}
	else if constexpr ( std::same_as< CleanT, JSValueHandle > )
	{
		return JSValueHandle::duplicateOf( ctx, value );
	}
	else if constexpr ( std::same_as< CleanT, std::optional< JSValueHandle > > )
	{
		if ( JS_IsUndefined( value ) ) return std::nullopt;

		return std::optional< JSValueHandle > { JSValueHandle::duplicateOf( ctx, value ) };
	}
	else if constexpr ( isSharedPtrType( ^^CleanT ) )
	{
		using Object = typename CleanT::element_type;
		static_assert(
			!std::is_const_v< Object >, "Bound objects must be held as std::shared_ptr< T >, not a const T" );
		static_assert( bindingClassProblem( ^^Object ).empty(), bindingClassProblem( ^^Object ) );

		if ( JS_IsNull( value ) ) return CleanT {};

		auto* handle { bindingHandle< Object >( ctx, value ) };

		if ( handle == nullptr )
			return std::unexpected { JSException::take( IDHANJSRuntime::fromContext( ctx )->sharedContext() ) };

		return CleanT { handle->m_instance };
	}
	else
	{
		static_assert( false, missingConverterMessage< T >() );
	}
}

} // namespace idhan::js
