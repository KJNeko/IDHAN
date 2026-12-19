#pragma once

#include "EmbeddingModule.hpp"
#include "GeneratorModule.hpp"
#include "MetadataModule.hpp"
#include "MimeModule.hpp"
#include "ThumbnailerModule.hpp"

namespace idhan::runner
{

// Check the exact base subobject used by the factory. A cross-cast alone can succeed
// for a sibling interface whose ModuleBase is different from the exported pointer.
template < typename Interface >
[[nodiscard]] bool exportedAs( ModuleBase& module )
{
	return static_cast< ModuleBase* >( dynamic_cast< Interface* >( &module ) ) == &module;
}

[[nodiscard]] inline bool matchesInterface( ModuleBase& module )
{
	switch ( module.type() )
	{
		case METADATA:
			return exportedAs< MetadataModuleI >( module );
		case THUMBNAILER:
			return exportedAs< ThumbnailerModuleI >( module );
		case GENERATOR:
			return exportedAs< GeneratorModuleI >( module );
		case EMBEDDING:
			return exportedAs< EmbeddingModuleI >( module );
		case MIME_PARSE:
			return exportedAs< MimeModuleI >( module );
		default:
			return false;
	}
}

} // namespace idhan::runner
