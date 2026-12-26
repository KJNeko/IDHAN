#include "FFMPEGMetadata.hpp"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <limits>
#include <memory>

#include "ffmpeg.hpp"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libswscale/swscale.h>
}

std::string_view FFMPEGMetadata::name()
{
	return "Video Metadata Module";
}

idhan::ModuleVersion FFMPEGMetadata::version()
{
	return { .m_major = 1, .m_minor = 0, .m_patch = 0 };
}

std::vector< idhan::MimeID > FFMPEGMetadata::handleableMimes()
{
	return ffmpeg_handleable_mimes;
}

std::expected< idhan::MetadataInfo, idhan::ModuleError > FFMPEGMetadata::parseFile( idhan::ModuleCallData& data )
{
	idhan::MetadataInfo base_info {};
	base_info.m_simple_type = idhan::SimpleMimeType::VIDEO;
	idhan::MetadataInfoVideo video_metadata {};

	OpaqueInfo opaque_info { .m_file = &data.file, .m_cursor = 0 };

	const auto avio_context { makeAVIOContext( opaque_info ) };
	if ( !avio_context )
	{
		return std::unexpected( idhan::ModuleError( "Failed to allocate AVIO context" ) );
	}

	AVFormatContext* format_context_raw { avformat_alloc_context() };
	if ( !format_context_raw )
	{
		return std::unexpected( idhan::ModuleError( "Failed to allocate format context" ) );
	}

	format_context_raw->pb = avio_context.get();
	format_context_raw->flags |= AVFMT_FLAG_CUSTOM_IO;

	if ( avformat_open_input( &format_context_raw, "", nullptr, nullptr ) < 0 )
	{
		return std::unexpected( idhan::ModuleError( "Failed to open file" ) );
	}

	const std::unique_ptr< AVFormatContext, AVFormatContextDeleter > format_context { format_context_raw };

	if ( avformat_find_stream_info( format_context.get(), nullptr ) < 0 )
	{
		return std::unexpected( idhan::ModuleError( "Failed to find stream info" ) );
	}

	bool has_video { false };
	bool has_audio { false };

	for ( unsigned int i = 0; i < format_context->nb_streams; ++i )
	{
		AVStream* stream = format_context->streams[ i ];
		AVCodecParameters* codecpar = stream->codecpar;

		if ( codecpar->codec_type == AVMEDIA_TYPE_VIDEO && !has_video )
		{
			has_video = true;
			video_metadata.width = codecpar->width;
			video_metadata.height = codecpar->height;

			if ( codecpar->bit_rate > 0 )
			{
				video_metadata.bitrate_bps = static_cast< int >(
					std::min< std::int64_t >( codecpar->bit_rate, std::numeric_limits< int >::max() ) );
			}
			else if ( format_context->bit_rate > 0 )
			{
				video_metadata.bitrate_bps = static_cast< int >(
					std::min< std::int64_t >( format_context->bit_rate, std::numeric_limits< int >::max() ) );
			}

			if ( stream->duration != AV_NOPTS_VALUE )
			{
				video_metadata.duration_s = static_cast< double >( stream->duration ) * av_q2d( stream->time_base );
			}
			else if ( format_context->duration != AV_NOPTS_VALUE )
			{
				video_metadata.duration_s = static_cast< double >( format_context->duration ) / AV_TIME_BASE;
			}

			if ( stream->avg_frame_rate.den > 0 )
			{
				video_metadata.fps = av_q2d( stream->avg_frame_rate );
			}
		}
		else if ( codecpar->codec_type == AVMEDIA_TYPE_AUDIO )
		{
			has_audio = true;
		}
	}

	video_metadata.has_audio = has_audio;

	base_info.m_metadata = video_metadata;

	return base_info;
}
