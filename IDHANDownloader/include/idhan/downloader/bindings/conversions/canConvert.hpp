#pragma once

#include <cmath>
#include <concepts>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <type_traits>
#include <vector>

#include "idhan/downloader/IDHANJSRuntime.hpp"
#include "idhan/downloader/bindings/reflect/BindingHandle.hpp"
#include "idhan/downloader/bindings/reflect/traits.hpp"
#include "idhan/downloader/handles/JSFunc.hpp"
#include "quickjs.h"

namespace idhan::js
{

enum class ConversionMatch
{
	none,
	coercible,
	exact
};

template < typename T >
bool isValidIntegralNumber( double number )
{
	if ( !std::isfinite( number ) || std::trunc( number ) != number ) return false;

	constexpr auto bits { std::numeric_limits< T >::digits };
	const double limit { std::ldexp( 1.0, bits ) };

	if constexpr ( std::is_signed_v< T > )
		return number >= -limit && number < limit;
	else
		return number >= 0.0 && number < limit;
}

template < typename T >
ConversionMatch matchFromJS( JSContext* ctx, JSValueConst value )
{
	using CleanT = std::remove_cvref_t< T >;

	if constexpr ( std::same_as< CleanT, bool > )
	{
		return JS_IsBool( value ) ? ConversionMatch::exact : ConversionMatch::none;
	}
	else if constexpr ( std::integral< CleanT > )
	{
		if ( !JS_IsNumber( value ) ) return ConversionMatch::none;

		double number {};
		if ( JS_ToFloat64( ctx, &number, value ) < 0 ) return ConversionMatch::none;

		return isValidIntegralNumber< CleanT >( number ) ? ConversionMatch::exact : ConversionMatch::none;
	}
	else if constexpr ( std::floating_point< CleanT > )
	{
		return JS_IsNumber( value ) ? ConversionMatch::exact : ConversionMatch::none;
	}
	else if constexpr ( std::same_as< CleanT, std::string > )
	{
		return JS_IsString( value ) ? ConversionMatch::exact : ConversionMatch::coercible;
	}
	else if constexpr ( isSpecializationOf( ^^CleanT, ^^std::optional ) )
	{
		if ( JS_IsUndefined( value ) ) return ConversionMatch::exact;

		using Element = typename CleanT::value_type;
		return matchFromJS< Element >( ctx, value );
	}
	else if constexpr ( isSpecializationOf( ^^CleanT, ^^std::vector ) )
	{
		const int is_array { JS_IsArray( ctx, value ) };
		return is_array > 0 ? ConversionMatch::exact : ConversionMatch::none;
	}
	else if constexpr ( isSharedPtrType( ^^CleanT ) )
	{
		if ( JS_IsNull( value ) ) return ConversionMatch::exact;

		using Object = typename CleanT::element_type;
		if ( !isInstalledBindingClass< Object >( ctx ) ) return ConversionMatch::none;

		return bindingHandle< Object >( value ) == nullptr ? ConversionMatch::none : ConversionMatch::exact;
	}
	else if constexpr ( std::same_as< CleanT, JSValueHandle > )
	{
		return ConversionMatch::exact;
	}
	else if constexpr ( std::same_as< CleanT, JSFunc > )
	{
		return JS_IsFunction( ctx, value ) ? ConversionMatch::exact : ConversionMatch::none;
	}
	else
	{
		return ConversionMatch::none;
	}
}

} // namespace idhan::js
