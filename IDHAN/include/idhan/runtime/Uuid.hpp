#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace idhan
{

struct Uuid
{
	std::array< std::uint8_t, 16 > bytes {};

	[[nodiscard]] static Uuid random();
	[[nodiscard]] static std::optional< Uuid > parse( std::string_view text );

	[[nodiscard]] bool isNil() const noexcept;
	[[nodiscard]] std::string toString() const;

	bool operator==( const Uuid& ) const = default;
};

} // namespace idhan
