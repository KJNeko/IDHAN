#pragma once
#include <json/value.h>

#include <expected>

#include "IDHANTypes.hpp"
#include "ModuleBase.hpp"
#include "ModuleSink.hpp"

namespace idhan
{

class FGL_EXPORT GeneratorModuleI : public ModuleBase
{
  public:

	GeneratorModuleI() = delete;

	GeneratorModuleI( ModuleCallbacks callbacks ) : ModuleBase( callbacks ) {}

	~GeneratorModuleI() override;

	[[nodiscard]] virtual std::vector< MimeID > handleableMimes() = 0;

	[[nodiscard]] virtual std::expected< void, idhan::ModuleError > generate(
		ModuleCallData& data,
		std::array< std::byte, 256 / 8 > desired_hash,
		ModuleSink& out ) = 0;

	ModuleType type() override;
};

} // namespace idhan