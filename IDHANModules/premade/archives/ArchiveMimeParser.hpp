#pragma once
#include "MimeModule.hpp"

class ArchiveMimeParser final : public idhan::MimeModuleI
{
  public:

	ArchiveMimeParser() = delete;

	ArchiveMimeParser( idhan::ModuleCallbacks callbacks ) : MimeModuleI( callbacks ) {}

	[[nodiscard]] std::string_view name() override;

	[[nodiscard]] idhan::ModuleVersion version() override;

	//! Each call opens its own libarchive handle, no shared state: safe to run concurrently
	[[nodiscard]] bool threadSafe() override { return true; }

	[[nodiscard]] idhan::ModuleResidency residency() override { return idhan::ModuleResidency::PERSISTENT; }

	[[nodiscard]] std::vector< idhan::MimeID > handleableMimes() override;

	[[nodiscard]] std::expected< idhan::MimeID, idhan::ModuleError > parseMime( idhan::ModuleCallData& data ) override;
};
