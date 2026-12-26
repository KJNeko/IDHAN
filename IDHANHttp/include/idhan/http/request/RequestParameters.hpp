#pragma once
#include <charconv>
#include <concepts>
#include <expected>
#include <meta>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "idhan/http/json/ValidatedJson.hpp"

namespace idhan::http
{
using ParameterValues = std::span< const std::pair< std::string, std::string > >;

struct ParameterView
{
	ParameterValues values;

	template < typename T >
	[[nodiscard]] std::expected< std::optional< T >, ParseError > optional( std::string_view ) const;
	template < typename T >
	[[nodiscard]] std::expected< std::vector< T >, ParseError > vector( std::string_view ) const;
};

class RequestParameters
{
	std::vector< std::pair< std::string, std::string > > m_values {};
	std::size_t m_path_count {};

  public:

	[[nodiscard]] static std::expected< RequestParameters, ParseError > parseQuery( std::string_view );
	void append( std::string name, std::string value );
	void appendPathParameters( const RequestParameters& path );

	[[nodiscard]] ParameterValues values() const noexcept { return m_values; }

	[[nodiscard]] ParameterView query() const noexcept { return { values().first( m_values.size() - m_path_count ) }; }

	template < typename T >
	[[nodiscard]] std::expected< T, ParseError > scalar( std::string_view name ) const
	{
		auto value { optional< T >( name ) };
		if ( !value ) return std::unexpected( std::move( value.error() ) );
		if ( !*value ) return std::unexpected( ParseError { std::string { name }, "is required" } );

		return std::move( **value );
	}

	template < typename T >
	[[nodiscard]] std::expected< std::optional< T >, ParseError > optional( std::string_view name ) const
	{
		return ParameterView { values() }.optional< T >( name );
	}

	template < typename T >
	[[nodiscard]] std::expected< std::vector< T >, ParseError > vector( std::string_view name ) const
	{
		return ParameterView { values() }.vector< T >( name );
	}
};

template < typename T >
std::expected< T, ParseError > parseParameter( const std::string_view name, const std::string_view text )
{
	if constexpr ( std::same_as< T, std::string > )
		return std::string { text };

	else if constexpr ( std::same_as< T, bool > )
	{
		if ( text == "true" || text == "1" ) return true;
		if ( text == "false" || text == "0" ) return false;

		return std::unexpected( ParseError { std::string { name }, "must be true, false, 1, or 0" } );
	}

	else if constexpr ( std::integral< T > )
	{
		T value {};
		const auto parsed { std::from_chars( text.data(), text.data() + text.size(), value ) };
		if ( parsed.ec == std::errc {} && parsed.ptr == text.data() + text.size() ) return value;
	}
	else if constexpr ( std::is_enum_v< T > )
	{
		std::string allowed;
		template for ( constexpr auto enumerator : std::define_static_array( std::meta::enumerators_of( ^^T ) ) )
		{
			const auto identifier { std::meta::identifier_of( enumerator ) };
			if ( text == identifier ) return [:enumerator:];

			if ( !allowed.empty() ) allowed += ", ";

			allowed += identifier;
		}
		return std::unexpected( ParseError { std::string { name }, "must be one of: " + allowed } );
	}

	return std::unexpected( ParseError { std::string { name }, "must be a valid value" } );
}

template < typename T >
std::expected< std::optional< T >, ParseError > ParameterView::optional( const std::string_view name ) const
{
	const std::pair< std::string, std::string >* result {};
	for ( const auto& value : values )
	{
		if ( value.first != name ) continue;

		if ( result ) return std::unexpected( ParseError { std::string { name }, "must not be repeated" } );

		result = &value;
	}

	if ( !result ) return std::optional< T > {};

	auto parsed { parseParameter< T >( name, result->second ) };
	if ( !parsed ) return std::unexpected( std::move( parsed.error() ) );

	return std::optional< T > { std::move( *parsed ) };
}

template < typename T >
std::expected< std::vector< T >, ParseError > ParameterView::vector( const std::string_view name ) const
{
	std::vector< T > result;
	for ( const auto& value : values )
	{
		if ( value.first != name ) continue;

		auto parsed { parseParameter< T >( name, value.second ) };
		if ( !parsed ) return std::unexpected( std::move( parsed.error() ) );

		result.push_back( std::move( *parsed ) );
	}

	return result;
}
} // namespace idhan::http
