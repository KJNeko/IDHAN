#pragma once

#include <cstddef>
#include <expected>
#include <format>
#include <functional>
#include <meta>
#include <type_traits>
#include <utility>

#include "helpers.hpp"
#include "idhan/downloader/IDHANJSRuntime.hpp"
#include "idhan/downloader/bindings/conversions/convertFromJS.hpp"
#include "quickjs.h"

namespace idhan::js
{

template < std::meta::info function, std::size_t FirstJSParameter = 0 >
std::expected< void, JSException > checkArgumentCount( JSContext* ctx, int argument_count )
{
	constexpr auto required_count { static_cast< int >( requiredArgumentCount( function ) - FirstJSParameter ) };

	if ( argument_count >= required_count ) return {};

	const auto message { std::format( "Expected at least {} args, got {}", required_count, argument_count ) };

	return std::unexpected {
		JSException::typeError( IDHANJSRuntime::fromContext( ctx )->sharedContext(), message.c_str() )
	};
}

template <
	typename Result,
	std::meta::info function,
	std::size_t FirstJSParameter,
	std::size_t ParamIndex = FirstJSParameter,
	typename Call,
	typename... Converted >
Result callWithJSArguments(
	JSContext* ctx,
	int argument_count,
	JSValueConst* arguments,
	Call&& call,
	Converted&&... converted )
{
	constexpr auto parameters { std::define_static_array( std::meta::parameters_of( function ) ) };

	if constexpr ( ParamIndex == parameters.size() )
	{
		return std::invoke( std::forward< Call >( call ), std::forward< Converted >( converted )... );
	}
	else
	{
		using Argument = std::remove_cvref_t< typename[:std::meta::type_of( parameters[ ParamIndex ] ):] >;

		constexpr auto argument_index { ParamIndex - FirstJSParameter };
		const bool provided { argument_index < static_cast< std::size_t >( argument_count ) };
		const JSValueConst value { provided ? arguments[ argument_index ] : JS_UNDEFINED };

		auto argument_e { convertFromJS< Argument >( ctx, value ) };
		if ( !argument_e.has_value() ) return std::unexpected { std::move( argument_e.error() ) };

		return callWithJSArguments< Result, function, FirstJSParameter, ParamIndex + 1 >(
			ctx,
			argument_count,
			arguments,
			std::forward< Call >( call ),
			std::forward< Converted >( converted )...,
			std::move( *argument_e ) );
	}
}

}
