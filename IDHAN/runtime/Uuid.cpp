#include "idhan/runtime/Uuid.hpp"

#include <folly/Random.h>
#include <folly/codec/Uuid.h>

#include <algorithm>

namespace idhan
{

Uuid Uuid::random()
{
	Uuid uuid {};
	folly::Random::secureRandom( uuid.bytes.data(), uuid.bytes.size() );

	uuid.bytes[ 6 ] = static_cast< std::uint8_t >( ( uuid.bytes[ 6 ] & 0x0F ) | 0x40 );
	uuid.bytes[ 8 ] = static_cast< std::uint8_t >( ( uuid.bytes[ 8 ] & 0x3F ) | 0x80 );
	return uuid;
}

std::optional< Uuid > Uuid::parse( const std::string_view text )
{
	if ( text.size() != 36 ) return std::nullopt;

	Uuid uuid {};
	if ( folly::uuid_parse( uuid.bytes.data(), text.data() ) != folly::UuidParseCode::SUCCESS ) return std::nullopt;

	return uuid;
}

bool Uuid::isNil() const noexcept
{
	return std::ranges::all_of( bytes, []( const std::uint8_t byte ) { return byte == 0; } );
}

std::string Uuid::toString() const
{
	std::string text {};
	folly::uuid_unparse_lower( text, bytes.data() );
	return text;
}

} // namespace idhan
