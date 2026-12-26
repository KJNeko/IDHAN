#pragma once

#include <map>
#include <optional>
#include <string>
#include <type_traits>
#include <variant>
#include <vector>

#include "idhan/http/json/possiblyMissing.hpp"

namespace idhan::http
{

template < typename T >
struct OptionalTraits : std::false_type
{
	static constexpr bool omits_empty { false };
};

template < typename T >
struct OptionalTraits< std::optional< T > > : std::true_type
{
	using Value = T;
	static constexpr bool omits_empty { false };
};

template < typename T >
struct OptionalTraits< possiblyMissing< T > > : std::true_type
{
	using Value = T;
	static constexpr bool omits_empty { true };
};

template < typename T >
struct VectorTraits : std::false_type
{};

template < typename T, typename A >
struct VectorTraits< std::vector< T, A > > : std::true_type
{
	using Value = T;
};

template < typename T >
struct VariantTraits : std::false_type
{};

template < typename... T >
struct VariantTraits< std::variant< T... > > : std::true_type
{};

template < typename T >
struct MapTraits : std::false_type
{};

template < typename V, typename C, typename A >
struct MapTraits< std::map< std::string, V, C, A > > : std::true_type
{
	using Value = V;
};

} // namespace idhan::http
