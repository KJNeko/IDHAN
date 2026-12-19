#pragma once
#include "ThumbnailerModule.hpp"

class ImageVipsThumbnailer final : public idhan::VipsThumbnailerModule
{
  public:

	ImageVipsThumbnailer() = delete;

	ImageVipsThumbnailer( idhan::ModuleCallbacks callbacks ) : VipsThumbnailerModule( callbacks ) {}

	[[nodiscard]] std::vector< idhan::MimeID > handleableMimes() override;

	[[nodiscard]] std::expected< idhan::ThumbnailInfo, idhan::ModuleError > render(
		idhan::ModuleCallData& data,
		std::size_t width,
		std::size_t height,
		idhan::ThumbnailFormat format ) override;

	[[nodiscard]] std::string_view name() override { return "JPG Thumbnailer"; }

	[[nodiscard]] idhan::ModuleVersion version() override { return { .m_major = 1, .m_minor = 0, .m_patch = 0 }; }

	//! No shared mutable state: each call builds its own vips image, safe to run concurrently
	[[nodiscard]] bool threadSafe() override { return true; }

	//! vips_thumbnail_source evaluates on the vips threadpool
	[[nodiscard]] bool singleThreaded() override { return false; }

	//! VIPS_INIT builds the operation and type registries; far too expensive to pay per call
	[[nodiscard]] idhan::ModuleResidency residency() override { return idhan::ModuleResidency::PERSISTENT; }
};
