#pragma once

#include <array>
#include <meta>
#include <ranges>
#include "idhan/http/openapi/OpenAPIDocument.hpp"
#include "idhan/http/openapi/OpenAPIOperations.hpp"

namespace idhan::http
{

template < std::meta::info Function >
consteval std::string compileOpenAPIFragment( OpenAPIAuthentication authentication )
{
	std::vector< OpenAPIComponent > components;
	std::vector< OpenAPIOperation > operations;
	if constexpr ( std::meta::annotations_of_with_type( Function, ^^UnrestrictedParameters ).empty() )
	{
		template for ( constexpr auto annotation : std::define_static_array( std::meta::annotations_of( Function ) ) )
		{
			if constexpr ( isEndpointAnnotation( annotation ) )
				operations.push_back( openAPIOperation< Function, annotation >( components, authentication ) );
		}
	}
	std::size_t record_size {};
	for ( const auto& operation : operations )
		record_size += operation.path.size() + operation.method.size() + operation.operation_id.size()
		             + operation.json.size() + 21;

	for ( const auto& component : components )
		record_size += component.name.size() + component.json.size() + component.type_name.size() + 17;

	std::string records;
	records.reserve( record_size );
	for ( const auto& operation : operations )
	{
		appendOpenAPIRecordField( records, "o" );
		appendOpenAPIRecordField( records, operation.path );
		appendOpenAPIRecordField( records, operation.method );
		appendOpenAPIRecordField( records, operation.operation_id );
		appendOpenAPIRecordField( records, operation.json );
	}
	for ( const auto& component : components )
	{
		appendOpenAPIRecordField( records, "s" );
		appendOpenAPIRecordField( records, component.name );
		appendOpenAPIRecordField( records, component.json );
		appendOpenAPIRecordField( records, component.type_name );
	}
	return records;
}

template < std::size_t Size >
consteval auto freezeOpenAPI( std::string_view text )
{
	if ( text.size() != Size ) throw "OpenAPI byte count mismatch";

	std::array< char, Size > result {};
	const auto* source { text.data() };
	auto* destination { result.data() };
	for ( std::size_t index {}; index < Size; ++index ) destination[ index ] = source[ index ];
	return result;
}

template < std::meta::info Function, OpenAPIAuthentication const & Authentication >
consteval auto freezeOpenAPIFragment()
{
	constexpr auto text { std::define_static_array( compileOpenAPIFragment< Function >( Authentication ) ) };
	return freezeOpenAPI< text.size() >( { text.data(), text.size() } );
}

template < std::meta::info Function, OpenAPIAuthentication const & Authentication >
inline constexpr auto compiledOpenAPIFragment { freezeOpenAPIFragment< Function, Authentication >() };

template < std::meta::info Members, OpenAPIAuthentication const & Authentication >
consteval auto compiledOpenAPIFragments()
{
	std::array< std::string_view, std::ranges::size( [:Members:] ) > fragments {};
	std::size_t index {};
	template for ( constexpr auto member : [:Members:] )
	{
		const auto& fragment { compiledOpenAPIFragment< member, Authentication > };
		fragments[ index++ ] = { fragment.data(), fragment.size() };
	}
	return fragments;
}

} // namespace idhan::http
