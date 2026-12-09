#pragma once

#include <cstdint>
#include <limits>
#include <string>
#include <string_view>

namespace idhan::http
{

constexpr void appendOpenAPIRecordField( std::string& records, std::string_view field )
{
	if ( field.size() > std::numeric_limits< std::uint32_t >::max() ) throw "OpenAPI fragment field is too large";

	const auto size { static_cast< std::uint32_t >( field.size() ) };
	for ( unsigned shift {}; shift < 32; shift += 8 ) records += static_cast< char >( ( size >> shift ) & 0xff );

	records += field;
}

constexpr std::string_view nextOpenAPIRecordField( std::string_view records, std::size_t& offset )
{
	if ( offset > records.size() ) throw "Truncated compiled OpenAPI fragment";

	if ( records.size() - offset < 4 ) throw "Truncated compiled OpenAPI fragment";

	std::uint32_t size {};
	for ( unsigned shift {}; shift < 32; shift += 8 )
		size |= static_cast< std::uint32_t >( static_cast< unsigned char >( records[ offset++ ] ) ) << shift;

	if ( size > records.size() - offset ) throw "Truncated compiled OpenAPI fragment";

	const auto value { records.substr( offset, size ) };
	offset += size;
	return value;
}

} // namespace idhan::http
