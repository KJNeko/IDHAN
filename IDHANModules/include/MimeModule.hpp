#pragma once
#include <expected>
#include <string_view>
#include <vector>

#include "IDHANTypes.hpp"
#include "ModuleBase.hpp"

namespace idhan
{

class FGL_EXPORT MimeModuleI : public ModuleBase
{
  public:

	MimeModuleI() = delete;

	MimeModuleI( ModuleCallbacks callbacks ) : ModuleBase( callbacks ) {}

	~MimeModuleI() override;

	[[nodiscard]] virtual std::vector< MimeID > handleableMimes() = 0;

	[[nodiscard]] virtual std::expected< MimeID, ModuleError > parseMime( ModuleCallData& data ) = 0;

	ModuleType type() override;
};

} // namespace idhan
