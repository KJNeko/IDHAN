#pragma once
#include "GeneratorModule.hpp"

//! Generator that extracts a specific member file from an archive, addressed by its SHA-256 hash.
class ArchiveGenerator final : public idhan::GeneratorModuleI
{
  public:

	ArchiveGenerator() = delete;

	ArchiveGenerator( idhan::ModuleCallbacks callbacks ) : GeneratorModuleI( callbacks ) {}

	[[nodiscard]] std::string_view name() override { return "Archive generator module"; }

	[[nodiscard]] idhan::ModuleVersion version() override { return { .m_major = 1, .m_minor = 0, .m_patch = 0 }; }

	//! Each call opens its own libarchive handle, no shared state: safe to run concurrently
	[[nodiscard]] bool threadSafe() override { return true; }

	[[nodiscard]] idhan::ModuleResidency residency() override { return idhan::ModuleResidency::PERSISTENT; }

	[[nodiscard]] std::vector< idhan::MimeID > handleableMimes() override;

	[[nodiscard]] std::expected< void, idhan::ModuleError > generate(
		idhan::ModuleCallData& data,
		std::array< std::byte, 256 / 8 > desired_hash,
		idhan::ModuleSink& out ) override;
};
