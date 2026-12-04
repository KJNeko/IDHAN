#pragma once

#include <cstdint>
#include <type_traits>

#include "idhan/http/request/RequestParameters.hpp"

namespace idhan::http::validation
{

template < std::integral T = std::int64_t >
struct Integer
{
	static_assert( !std::same_as< T, bool > );
	using Value = T;
	static constexpr bool positive { false };

	[[nodiscard]] static std::expected< void, ParseError > validate(
		const std::string_view name,
		const std::string_view text )
	{
		auto value_e { parseParameter< T >( name, text ) };
		if ( !value_e.has_value() ) return std::unexpected( std::move( value_e.error() ) );

		return {};
	}
};

template < std::integral T = std::int64_t >
struct PositiveInteger : Integer< T >
{
	static constexpr bool positive { true };

	[[nodiscard]] static std::expected< void, ParseError > validate(
		const std::string_view name,
		const std::string_view text )
	{
		auto value_e { parseParameter< T >( name, text ) };
		if ( !value_e.has_value() ) return std::unexpected( std::move( value_e.error() ) );

		if ( value_e.value() <= 0 )
			return std::unexpected( ParseError { std::string { name }, "must be a positive integer" } );

		return {};
	}
};

} // namespace idhan::http::validation
