#include "ThumbnailerModule.hpp"

#include <vips/vips.h>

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
	std::size_t output_length { 0 };
	const std::unique_ptr< std::byte, decltype( &g_free ) > image_data {
		static_cast< std::byte* >( vips_image_write_to_memory( image.get(), &output_length ) ), &g_free
	};
	if ( !image_data ) throw std::runtime_error( "vips_image_write_to_memory failed" );

	m_pixel_data.assign( image_data.get(), image_data.get() + output_length );
}

ThumbnailerModuleI::~ThumbnailerModuleI() = default;

std::expected< ThumbnailInfo, ModuleError > ThumbnailerModuleI::createThumbnailFile(
	ModuleCallData& data,
	const std::size_t width,
	const std::size_t height )
{
	auto thumbnail_e { createThumbnailRaw( data, width, height ) };
	if ( !thumbnail_e.has_value() ) return std::unexpected( thumbnail_e.error() );

	auto& thumbnail { thumbnail_e.value() };
	if ( thumbnail.m_format != ThumbnailFormat::RGB ) return std::move( thumbnail );

	const auto& [ thumbnail_rgb, thumbnail_width, thumbnail_height, cache_thumbnail, format ] = thumbnail;

	VipsImagePtr rgb_image { vips_image_new_from_memory_copy(
		thumbnail_rgb.data(),
		thumbnail_rgb.size(),
		static_cast< int >( thumbnail_width ),
		static_cast< int >( thumbnail_height ),
		3,
		VIPS_FORMAT_UCHAR ) };
	if ( !rgb_image ) return std::unexpected( ModuleError { "Failed to wrap thumbnail pixels" } );

	void* buffer { nullptr };
	std::size_t size { 0 };
	if ( vips_image_write_to_buffer( rgb_image.get(), ".webp", &buffer, &size, nullptr ) != 0 )
		return std::unexpected( ModuleError { "Failed to encode thumbnail to WEBP" } );

	const std::unique_ptr< std::byte, decltype( &g_free ) > encoded { static_cast< std::byte* >( buffer ), &g_free };
	ThumbnailInfo info {};
	info.m_pixel_data.assign( encoded.get(), encoded.get() + size );
	info.width = thumbnail_width;
	info.height = thumbnail_height;
	info.cache_thumbnail = cache_thumbnail;
	info.m_format = ThumbnailFormat::ENCODED;

	return info;
}

ModuleType ThumbnailerModuleI::type()
{
	return ModuleTypeFlags::THUMBNAILER;
}
} // namespace idhan
