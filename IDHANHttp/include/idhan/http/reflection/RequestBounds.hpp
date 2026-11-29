#pragma once

#include <concepts>
#include <cstdint>
#include <meta>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "idhan/http/reflection/JsonTypeTraits.hpp"

namespace idhan::http
{

struct Minimum
{
	std::int64_t value;
};

struct Maximum
{
	std::int64_t value;
};

struct RequestBound
{
	enum class Kind
	{
		minimum,
		maximum
	};
	Kind kind;
	std::int64_t value;

	[[nodiscard]] std::string requirement() const
	{
		return ( kind == Kind::minimum ? "must be at least " : "must be at most " ) + std::to_string( value );
	}
};

template < std::meta::info Member >
consteval auto requestMemberBounds()
{
	std::vector< RequestBound > bounds;
	for ( const auto annotation : std::meta::annotations_of_with_type( Member, ^^Minimum ) )
		bounds.push_back( { RequestBound::Kind::minimum, std::meta::extract< Minimum >( annotation ).value } );

	for ( const auto annotation : std::meta::annotations_of_with_type( Member, ^^Maximum ) )
		bounds.push_back( { RequestBound::Kind::maximum, std::meta::extract< Maximum >( annotation ).value } );

	return std::define_static_array( bounds );
}

template < typename T >
[[nodiscard]] bool requestValueWithinBound( const T& value, const RequestBound bound )
{
	if constexpr ( OptionalTraits< T >::value )
		return !value.has_value() || requestValueWithinBound( value.value(), bound );
	else if constexpr ( VectorTraits< T >::value )
	{
		for ( const auto& item : value )
			if ( !requestValueWithinBound( item, bound ) ) return false;

		return true;
	}
	else
	{
		static_assert( std::integral< T > && !std::same_as< T, bool > );
		if ( bound.kind == RequestBound::Kind::minimum ) return std::cmp_greater_equal( value, bound.value );

		return std::cmp_less_equal( value, bound.value );
	}
}

template < std::meta::info Member, typename T >
[[nodiscard]] std::optional< RequestBound > failedRequestBound( const T& value )
{
	template for ( constexpr auto bound : requestMemberBounds< Member >() )
	{
		if ( !requestValueWithinBound( value, bound ) ) return bound;
	}
	return std::nullopt;
}

} // namespace idhan::http
