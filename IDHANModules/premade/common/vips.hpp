#pragma once
#include <vips/vips.h>

#include <cstddef>
#include <limits>
#include <mutex>
#include <span>
#include <unordered_set>
#include <vector>

#include "MimeIDs.hpp"
#include "ModuleFile.hpp"
#include "ThumbnailInfo.hpp"

inline const std::unordered_set< idhan::MimeID > VIPS_MIMES {
	idhan::mime_ids::IMAGE_PNG,  idhan::mime_ids::IMAGE_JPEG,    idhan::mime_ids::IMAGE_WEBP,
	idhan::mime_ids::IMAGE_AVIF, idhan::mime_ids::ANIMATION_GIF, idhan::mime_ids::ANIMATION_APNG,
	idhan::mime_ids::IMAGE_TIFF
};

inline const std::unordered_set< idhan::MimeID > VIPS_STATIC_IMAGE_MIMES {
	idhan::mime_ids::IMAGE_PNG,
	idhan::mime_ids::IMAGE_JPEG,
	idhan::mime_ids::IMAGE_WEBP,
	idhan::mime_ids::IMAGE_AVIF,
	idhan::mime_ids::IMAGE_TIFF
};

inline std::vector< idhan::MimeID > vipsHandleable()
{
	return { VIPS_MIMES.begin(), VIPS_MIMES.end() };
}

class VipsModuleSource
{
	const idhan::ModuleFile* m_file { nullptr };
	VipsSource* m_source { nullptr };

	mutable std::mutex m_mutex {};
	std::size_t m_position { 0 };

	//! Serves a read signal. Short reads are how a source signals end of file, so a read past the
	//! end returning zero is correct rather than an error.
	static gint64 onRead( VipsSourceCustom*, void* const buffer, const gint64 length, void* const user )
	{
		auto* const self { static_cast< VipsModuleSource* >( user ) };
		if ( self == nullptr || buffer == nullptr || length <= 0 ) return 0;

		const std::lock_guard< std::mutex > guard { self->m_mutex };

		const auto count { self->m_file->read(
			std::span< std::byte > { static_cast< std::byte* >( buffer ), static_cast< std::size_t >( length ) },
			self->m_position ) };

		if ( !count ) return -1;

		self->m_position += *count;

		return static_cast< gint64 >( *count );
	}

	static gint64 onSeek( VipsSourceCustom*, const gint64 offset, const int whence, void* const user )
	{
		auto* const self { static_cast< VipsModuleSource* >( user ) };
		if ( self == nullptr ) return -1;

		const std::lock_guard< std::mutex > guard { self->m_mutex };

		const auto size { static_cast< gint64 >( self->m_file->size() ) };

		gint64 target { 0 };
		switch ( whence )
		{
			case SEEK_SET:
				target = offset;
				break;
			case SEEK_CUR:
				target = static_cast< gint64 >( self->m_position ) + offset;
				break;
			case SEEK_END:
				target = size + offset;
				break;
			default:
				return -1;
		}

		if ( target < 0 ) return -1;

		self->m_position = static_cast< std::size_t >( target );

		return target;
	}

  public:

	explicit VipsModuleSource( const idhan::ModuleFile& file ) : m_file( &file )
	{
		// libvips borrows the bytes. Callers finish lazy evaluation before releasing the file.
		const auto bytes { file.mapped() };
		if ( !bytes.empty() && bytes.size() == file.size() )
		{
			m_source = vips_source_new_from_memory( bytes.data(), bytes.size() );
			return;
		}

		m_source = VIPS_SOURCE( vips_source_custom_new() );
		if ( m_source == nullptr ) return;

		g_signal_connect( m_source, "read", reinterpret_cast< GCallback >( &VipsModuleSource::onRead ), this );
		g_signal_connect( m_source, "seek", reinterpret_cast< GCallback >( &VipsModuleSource::onSeek ), this );
	}

	~VipsModuleSource()
	{
		if ( m_source != nullptr ) g_object_unref( m_source );
	}

	VipsModuleSource( const VipsModuleSource& ) = delete;
	VipsModuleSource& operator=( const VipsModuleSource& ) = delete;
	VipsModuleSource( VipsModuleSource&& ) = delete;
	VipsModuleSource& operator=( VipsModuleSource&& ) = delete;

	[[nodiscard]] bool valid() const { return m_source != nullptr; }

	[[nodiscard]] VipsSource* get() const { return m_source; }

	//! The caller must evaluate the image while the source and its file are alive.
	[[nodiscard]] std::expected< idhan::VipsImagePtr, idhan::ModuleError > thumbnail(
		std::size_t width,
		std::size_t height,
		bool force_exact = false ) const
	{
		using namespace idhan;

		if ( width == 0 || height == 0 || width > std::numeric_limits< int >::max()
		     || height > std::numeric_limits< int >::max() )
			return std::unexpected( ModuleError { "Invalid thumbnail dimensions" } );

		VipsImage* thumb_raw { nullptr };
		if ( vips_thumbnail_source(
				 get(),
				 &thumb_raw,
				 static_cast< int >( width ),
				 "height",
				 static_cast< int >( height ),
				 "size",
				 force_exact ? VIPS_SIZE_FORCE : VIPS_SIZE_BOTH,
				 nullptr )
		     != 0 )
			return std::unexpected( ModuleError { "Failed to generate thumbnail" } );

		VipsImagePtr thumb { thumb_raw };
		if ( vips_image_get_interpretation( thumb.get() ) != VIPS_INTERPRETATION_sRGB )
		{
			VipsImage* srgb_raw { nullptr };
			if ( vips_colourspace( thumb.get(), &srgb_raw, VIPS_INTERPRETATION_sRGB, nullptr ) != 0 )
				return std::unexpected( ModuleError { "Failed to convert to sRGB" } );
			thumb.reset( srgb_raw );
		}

		if ( vips_image_hasalpha( thumb.get() ) )
		{
			VipsImage* flat_raw { nullptr };
			if ( vips_flatten( thumb.get(), &flat_raw, nullptr ) != 0 )
				return std::unexpected( ModuleError { "Failed to flatten alpha channel" } );
			thumb.reset( flat_raw );
		}

		return thumb;
	}
};
