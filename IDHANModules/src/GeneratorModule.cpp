#include "GeneratorModule.hpp"

namespace idhan
{

GeneratorModuleI::~GeneratorModuleI() = default;

ModuleType GeneratorModuleI::type()
{
	return ModuleTypeFlags::GENERATOR;
}

} // namespace idhan