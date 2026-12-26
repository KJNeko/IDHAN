#include "ThumbnailerModule.hpp"

#include <vips/vips.h>

#include <algorithm>
#include <limits>
#include <memory>
#include <stdexcept>

#include "ThumbnailInfo.hpp"

namespace idhan
{

ThumbnailInfo::ThumbnailInfo( VipsImagePtr&& image, const bool do_cache_thumbnail ) :
  width( static_cast< std::size_t >( vips_image_get_width( image.get() ) ) ),
  height( static_cast< std::size_t >( vips_image_get_height( image.get() ) ) ),
  cache_thumbnail( do_cache_thumbnail )
{
	if ( vips_image_get_bands( image.get() ) != 3 || vips_image_get_format( image.get() ) != VIPS_FORMAT_UCHAR )
		throw std::runtime_error( "Expected an 8-bit RGB thumbnail" );

	// Let libvips evaluate directly into the caller's final pixel buffer.
	m_pixel_data.resize( width * height * 3 );
	VipsImagePtr output { vips_image_new_from_memory(
		m_pixel_data.data(),
		m_pixel_data.size(),
		static_cast< int >( width ),
		static_cast< int >( height ),
		3,
		VIPS_FORMAT_UCHAR ) };
	if ( !output || vips_image_write( image.get(), output.get() ) != 0 )
		throw std::runtime_error( "Failed to render thumbnail pixels" );
}

namespace
{
std::expected< ThumbnailInfo, ModuleError > encodeWebp( VipsImage* image, bool cache )
{
	void* buffer { nullptr };
	std::size_t size { 0 };
	// A thumbnail must not inherit EXIF, XMP or other metadata from the original file.
	if ( vips_webpsave_buffer( image, &buffer, &size, "keep", VIPS_FOREIGN_KEEP_NONE, nullptr ) != 0 )
		return std::unexpected( ModuleError { "Failed to encode thumbnail to WebP" } );

	const std::unique_ptr< std::byte, decltype( &g_free ) > encoded { static_cast< std::byte* >( buffer ), &g_free };
	ThumbnailInfo info {};
	info.m_pixel_data.assign( encoded.get(), encoded.get() + size );
	info.width = static_cast< std::size_t >( vips_image_get_width( image ) );
	info.height = static_cast< std::size_t >( vips_image_get_height( image ) );
	info.cache_thumbnail = cache;
	info.m_format = ThumbnailFormat::ENCODED;
	return info;
}
} // namespace

std::expected< ThumbnailInfo, ModuleError > VipsThumbnailerModule::finish(
	VipsImagePtr image,
	ThumbnailFormat format,
	bool cache )
{
	if ( format == ThumbnailFormat::ENCODED ) return encodeWebp( image.get(), cache );
	return ThumbnailInfo { std::move( image ), cache };
}

std::expected< ThumbnailInfo, ModuleError > VipsThumbnailerModule::resizeRgb(
	VipsImage* image,
	std::size_t width,
	std::size_t height,
	ThumbnailFormat format )
{
	const auto scale { std::min(
		static_cast< double >( width ) / vips_image_get_width( image ),
		static_cast< double >( height ) / vips_image_get_height( image ) ) };

	VipsImage* resized { nullptr };
	if ( vips_resize( image, &resized, scale, nullptr ) != 0 )
		return std::unexpected( ModuleError { "Failed to resize thumbnail" } );

	return finish( VipsImagePtr { resized }, format );
}

ThumbnailerModuleI::~ThumbnailerModuleI() = default;

std::expected< ThumbnailInfo, ModuleError > ThumbnailerModuleI::createThumbnailFile(
	ModuleCallData& data,
	const std::size_t width,
	const std::size_t height )
{
	// Keep the original module vtable intact. A single-member archive can also forward raw pixels.
	auto* const vips { dynamic_cast< VipsThumbnailerModule* >( this ) };
	auto thumbnail {
		vips ? vips->render( data, width, height, ThumbnailFormat::ENCODED ) : createThumbnailRaw( data, width, height )
	};
	if ( !thumbnail || thumbnail->m_format != ThumbnailFormat::RGB ) return thumbnail;

	const auto& [ pixels, w, h, cache, format ] = *thumbnail;
	if ( w == 0 || h == 0 || w > std::numeric_limits< int >::max() || h > std::numeric_limits< int >::max()
	     || pixels.size() != w * h * 3 )
		return std::unexpected( ModuleError { "Invalid RGB thumbnail dimensions" } );

	VipsImagePtr rgb { vips_image_new_from_memory(
		pixels.data(), pixels.size(), static_cast< int >( w ), static_cast< int >( h ), 3, VIPS_FORMAT_UCHAR ) };
	if ( !rgb ) return std::unexpected( ModuleError { "Failed to wrap thumbnail pixels" } );

	return encodeWebp( rgb.get(), cache );
}

ModuleType ThumbnailerModuleI::type()
{
	return ModuleTypeFlags::THUMBNAILER;
}
} // namespace idhan
