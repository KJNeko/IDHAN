#include "MetadataModule.hpp"

#include <iomanip>
#include <iostream>

namespace idhan
{

MetadataModuleI::~MetadataModuleI() = default;

ModuleType MetadataModuleI::type()
{
	return ModuleTypeFlags::METADATA;
}
} // namespace idhan
