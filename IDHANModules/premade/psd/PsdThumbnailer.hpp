#pragma once
#include "ThumbnailerModule.hpp"

class PsdThumbnailer final : public idhan::VipsThumbnailerModule
{
  public:

	PsdThumbnailer() = delete;

	PsdThumbnailer( idhan::ModuleCallbacks callbacks ) : VipsThumbnailerModule( callbacks ) {}

	[[nodiscard]] std::vector< idhan::MimeID > handleableMimes() override;

	[[nodiscard]] std::string_view name() override;

	[[nodiscard]] idhan::ModuleVersion version() override;

	//! Pure parsing of the input buffer, no shared mutable state: safe to run concurrently
	[[nodiscard]] bool threadSafe() override { return true; }

	//! Composites through vips, so this worker pays VIPS_INIT
	[[nodiscard]] idhan::ModuleResidency residency() override { return idhan::ModuleResidency::PERSISTENT; }

	[[nodiscard]] std::expected< idhan::ThumbnailInfo, idhan::ModuleError > render(
		idhan::ModuleCallData& data,
		std::size_t width,
		std::size_t height,
		idhan::ThumbnailFormat format ) override;
};
