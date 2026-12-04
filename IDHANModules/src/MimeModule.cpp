#include "MimeModule.hpp"

namespace idhan
{

MimeModuleI::~MimeModuleI() = default;

ModuleType MimeModuleI::type()
{
	return ModuleTypeFlags::MIME_PARSE;
}

} // namespace idhan
