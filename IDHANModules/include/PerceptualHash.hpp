#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>

#include "IDHANTypes.hpp"
#include "ModuleCommon.hpp"

struct _VipsImage;
using VipsImage = _VipsImage;

namespace idhan
{

using PerceptualHash = std::array< std::byte, 8 >;

[[nodiscard]] std::uint8_t perceptualHashDistance( const PerceptualHash& left, const PerceptualHash& right );

[[nodiscard]] std::expected< std::optional< PerceptualHash >, ModuleError > generatePerceptualHash( VipsImage* image );

} // namespace idhan
