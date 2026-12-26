#pragma once

#include <concepts>
#include <cstdint>

#include "idhan/http/reflection/AnnotationText.hpp"

namespace idhan::http
{

struct Summary
{
	AnnotationText summary;
};

struct Description
{
	AnnotationText description;
};

struct Group
{
	AnnotationText name;
};

struct SchemaName
{
	AnnotationText schema_name;
};

template < typename T >
struct Output
{
	using Body = T;
	std::uint16_t response_status;

	consteval explicit Output( const std::uint16_t status ) : response_status { status }
	{
		static_assert( !std::same_as< T, void > );
		if ( status < 400 || status > 599 ) throw "Output annotations are reserved for error statuses";
	}
};

} // namespace idhan::http
