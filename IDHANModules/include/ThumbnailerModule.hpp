#pragma once

#include <expected>
#include <string_view>
#include <vector>

#include "ModuleBase.hpp"

namespace idhan
{

class FGL_EXPORT ThumbnailerModuleI : public ModuleBase
{
  public:

	ThumbnailerModuleI() = delete;

	ThumbnailerModuleI( ModuleCallbacks callbacks ) : ModuleBase( callbacks ) {}

	~ThumbnailerModuleI() override;

	[[nodiscard]] virtual std::vector< MimeID > handleableMimes() = 0;

	[[nodiscard]] virtual std::expected< ThumbnailInfo, ModuleError > createThumbnailRaw(
		ModuleCallData& data,
		std::size_t width,
		std::size_t height ) = 0;

	[[nodiscard]] std::expected< ThumbnailInfo, ModuleError > createThumbnailFile(
		ModuleCallData& data,
		std::size_t width,
		std::size_t height );

	ModuleType type() final;
};

//! Optional base for thumbnailers that can encode before their borrowed image data expires.
//! Existing thumbnailers can continue returning raw pixels or an already encoded animation.
class FGL_EXPORT VipsThumbnailerModule : public ThumbnailerModuleI
{
  public:

	using ThumbnailerModuleI::ThumbnailerModuleI;

	[[nodiscard]] std::expected< ThumbnailInfo, ModuleError > createThumbnailRaw(
		ModuleCallData& data,
		std::size_t width,
		std::size_t height ) final
	{
		return render( data, width, height, ThumbnailFormat::RGB );
	}

	[[nodiscard]] virtual std::expected< ThumbnailInfo, ModuleError > render(
		ModuleCallData& data,
		std::size_t width,
		std::size_t height,
		ThumbnailFormat format ) = 0;

  protected:

	[[nodiscard]] static std::expected< ThumbnailInfo, ModuleError > finish(
		VipsImagePtr image,
		ThumbnailFormat format,
		bool cache = true );

	[[nodiscard]] static std::expected< ThumbnailInfo, ModuleError > resizeRgb(
		VipsImage* image,
		std::size_t width,
		std::size_t height,
		ThumbnailFormat format );
};
} // namespace idhan
