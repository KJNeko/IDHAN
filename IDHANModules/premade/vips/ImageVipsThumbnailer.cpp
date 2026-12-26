#include "ImageVipsThumbnailer.hpp"

#include <vips/vips.h>

#include "vips.hpp"

using namespace idhan;

std::vector< idhan::MimeID > ImageVipsThumbnailer::handleableMimes()
{
	return vipsHandleable();
}

std::expected< ThumbnailInfo, ModuleError > ImageVipsThumbnailer::render(
	ModuleCallData& data,
	std::size_t width,
	std::size_t height,
	idhan::ThumbnailFormat format )
{
	if ( !VIPS_MIMES.contains( data.mime_id ) ) return std::unexpected( ModuleError { "Unsupported mime type" } );

	VipsModuleSource source { data.file };
	if ( !source.valid() ) return std::unexpected( ModuleError { "Failed to open the file as a vips source" } );

	const bool force_exact { data.extra.isObject() && data.extra[ "resize_mode" ].isString()
		                     && data.extra[ "resize_mode" ].asString() == "force" };

	auto thumb { source.thumbnail( width, height, force_exact ) };
	if ( !thumb ) return std::unexpected( thumb.error() );

	return finish( std::move( *thumb ), format, !force_exact );
}
