#include "RecordMetadata.hpp"

#include <bitset>
#include <format>
#include <memory>
#include <optional>
#include <utility>
#include <variant>
#include <vector>

#include "MetadataInfo.hpp"
#include "db/fileInfo.hpp"
#include "db/records.hpp"
#include "filesystem/PathHelpers.hpp"
#include "filesystem/clusters/ClusterAccess.hpp"
#include "idhan/SHA256.hpp"
#include "idhan/db/DBContext.hpp"
#include "idhan/db/DBTransaction.hpp"
#include "modules/CallInput.hpp"
#include "modules/ModuleLoader.hpp"
#include "modules/RemoteModule.hpp"

namespace idhan::metadata
{

[[nodiscard]] static std::bitset< 64 > phashToBitset( const PerceptualHash& phash )
{
	std::uint64_t value {};
	for ( const auto byte : phash ) value = ( value << 8 ) | std::to_integer< std::uint64_t >( byte );
	return std::bitset< 64 > { value };
}

[[nodiscard]] static runtime::Task< std::expected< void, MetadataError > > writeRecordMetadata(
	db::DBTransaction& db,
	const RecordID record_id,
	const MetadataInfo& metadata )
{
	const auto simple_type { metadata.m_simple_type };

	if ( metadata.m_extra.isNull() )
	{
		db::DBBindings bindings {};
		bindings.bind( record_id );
		bindings.bind( static_cast< SmallInt >( std::to_underlying( simple_type ) ) );
		co_await db
			.query(
				//language=postgresql
				R"SQL(
					INSERT INTO metadata (record_id, simple_mime_type)
					    VALUES ($1, $2)
					ON CONFLICT (record_id)
					    DO UPDATE SET
					        simple_mime_type = $2
				)SQL",
				std::move( bindings ) )
			.result();
	}
	else
	{
		db::DBBindings bindings {};
		bindings.bind( record_id );
		bindings.bind( static_cast< SmallInt >( std::to_underlying( simple_type ) ) );
		bindings.bind( metadata.m_extra.toStyledString() );
		co_await db
			.query(
				//language=postgresql
				R"SQL(
					INSERT INTO metadata (record_id, simple_mime_type, json)
					    VALUES ($1, $2, $3::json)
					ON CONFLICT (record_id)
					    DO UPDATE SET
					        simple_mime_type = $2,
					        json = $3::json
				)SQL",
				std::move( bindings ) )
			.result();
	}

	switch ( simple_type )
	{
		case SimpleMimeType::IMAGE_PROJECT:
			{
				const auto& project_metadata { std::get< MetadataInfoImageProject >( metadata.m_metadata ) };
				db::DBBindings bindings {};
				bindings.bind( record_id );
				bindings.bind( static_cast< std::int32_t >( project_metadata.image_info.width ) );
				bindings.bind( static_cast< std::int32_t >( project_metadata.image_info.height ) );
				bindings.bind( static_cast< SmallInt >( project_metadata.image_info.channels ) );
				bindings.bind( static_cast< SmallInt >( project_metadata.layers ) );
				co_await db
					.query(
						//language=postgresql
						R"SQL(
							-- $1: RecordID; $2: width; $3: height; $4: channels; $5: layers.
							INSERT INTO image_project_metadata (record_id, width, height, channels, layers)
							VALUES ($1, $2, $3, $4, $5)
							ON CONFLICT (record_id)
							    DO UPDATE SET width    = $2,
							                  height   = $3,
							                  channels = $4,
							                  layers   = $5;
						)SQL",
						std::move( bindings ) )
					.result();
				break;
			}
		case SimpleMimeType::IMAGE_TYPE:
			{
				const auto& image_metadata { std::get< MetadataInfoImage >( metadata.m_metadata ) };

				std::optional< std::bitset< 64 > > phash {};
				if ( image_metadata.phash ) phash = phashToBitset( *image_metadata.phash );

				const auto& embedded { image_metadata.embedded };
				const auto& encoding { image_metadata.encoding };

				std::optional< bool > lossless {};
				std::optional< SmallInt > quality {};
				std::optional< SmallInt > subsampling {};
				std::optional< bool > progressive {};

				if ( encoding )
				{
					lossless = encoding->lossless;
					subsampling = static_cast< SmallInt >( std::to_underlying( encoding->subsampling ) );
					progressive = encoding->progressive;
					if ( encoding->quality ) quality = static_cast< SmallInt >( *encoding->quality );
				}

				db::DBBindings bindings {};
				bindings.bind( record_id );
				bindings.bind( static_cast< std::int32_t >( image_metadata.width ) );
				bindings.bind( static_cast< std::int32_t >( image_metadata.height ) );
				bindings.bind( static_cast< SmallInt >( image_metadata.channels ) );
				bindings.bind( phash );
				bindings.bind( embedded.exif );
				bindings.bind( embedded.gps );
				bindings.bind( embedded.xmp );
				bindings.bind( embedded.iptc );
				bindings.bind( embedded.icc_profile );
				bindings.bind( lossless );
				bindings.bind( quality );
				bindings.bind( subsampling );
				bindings.bind( progressive );
				bindings.bind( image_metadata.comment );

				co_await db
					.query(
						//language=postgresql
						R"SQL(
							-- $1: RecordID; $2: width; $3: height; $4: channels; $5: optional perceptual hash.
							-- $6..$10: EXIF, GPS, XMP, IPTC, and ICC-profile flags.
							-- $11: lossless; $12: quality; $13: subsampling; $14: progressive; $15: comment.
							INSERT INTO image_metadata (record_id, width, height, channels, phash, has_exif, has_gps, has_xmp, has_iptc,
							                            has_icc_profile, lossless, quality, subsampling, progressive, comment)
							VALUES ($1, $2, $3, $4, $5::bit(64), $6, $7, $8, $9, $10, $11, $12, $13, $14, $15)
							ON CONFLICT (record_id)
							    DO UPDATE SET width           = $2,
							                  height          = $3,
							                  channels        = $4,
							                  phash           = $5::bit(64),
							                  has_exif        = $6,
							                  has_gps         = $7,
							                  has_xmp         = $8,
							                  has_iptc        = $9,
							                  has_icc_profile = $10,
							                  lossless        = $11,
							                  quality         = $12,
							                  subsampling     = $13,
							                  progressive     = $14,
							                  comment         = $15;
						)SQL",
						std::move( bindings ) )
					.result();
				break;
			}
		case SimpleMimeType::VIDEO:
			{
				const auto& video_metadata { std::get< MetadataInfoVideo >( metadata.m_metadata ) };
				db::DBBindings bindings {};
				bindings.bind( record_id );
				bindings.bind( static_cast< std::int32_t >( video_metadata.width ) );
				bindings.bind( static_cast< std::int32_t >( video_metadata.height ) );
				bindings.bind( static_cast< std::int32_t >( video_metadata.bitrate_bps ) );
				bindings.bind( video_metadata.duration_s );
				bindings.bind( video_metadata.fps );
				bindings.bind( video_metadata.has_audio );
				co_await db
					.query(
						//language=postgresql
						R"SQL(
							-- $1: RecordID; $2: width; $3: height; $4: bitrate; $5: duration; $6: frame rate; $7: has audio.
							INSERT INTO video_metadata (record_id, width, height, bitrate, duration, framerate, has_audio)
							VALUES ($1, $2, $3, $4, $5, $6, $7)
							ON CONFLICT (record_id)
							    DO UPDATE SET width     = $2,
							                  height    = $3,
							                  bitrate   = $4,
							                  duration  = $5,
							                  framerate = $6,
							                  has_audio = $7;
						)SQL",
						std::move( bindings ) )
					.result();
				break;
			}
		case SimpleMimeType::ARCHIVE:
			{
				const auto& archive_metadata { std::get< MetadataInfoArchive >( metadata.m_metadata ) };

				std::vector< RecordID > records {};
				std::vector< std::string > paths {};
				records.reserve( archive_metadata.contained_records.size() );
				paths.reserve( archive_metadata.contained_records.size() );

				for ( const auto& [ record_sha256, path ] : archive_metadata.contained_records )
				{
					const SHA256 sha256 { SHA256::fromBuffer( record_sha256 ) };

					auto contained_record_id { co_await db::ensureRecord( sha256, db ) };
					if ( !contained_record_id )
						co_return std::unexpected( MetadataError( 500, std::move( contained_record_id.error() ) ) );

					records.emplace_back( *contained_record_id );
					paths.emplace_back( path );
				}

				db::DBBindings archive_lookup_bindings {};
				archive_lookup_bindings.bind( record_id );
				const auto existing_metadata {
					co_await db
						.query(
							//language=postgresql
							R"SQL(
								SELECT
								    archive_id
								FROM archive_metadata
								WHERE record_id = $1
							)SQL",
							std::move( archive_lookup_bindings ) )
						.rows< std::int32_t >()
				};

				std::int32_t archive_id { 0 };
				if ( !existing_metadata.empty() ) archive_id = std::get< 0 >( existing_metadata.row( 0 ) );

				if ( archive_id == 0 )
				{
					const auto inserted_archive_id {
						co_await db
								 .query(
									 //language=postgresql
									 R"SQL(
									INSERT INTO archives DEFAULT
									    VALUES
									    RETURNING archive_id
								)SQL" )
								 .rows< std::int32_t >()
					};
					archive_id = std::get< 0 >( inserted_archive_id.row( 0 ) );
				}

				db::DBBindings delete_bindings {};
				delete_bindings.bind( archive_id );
				delete_bindings.bind( paths );
				co_await db
					.query(
						//language=postgresql
						R"SQL(
							DELETE FROM archive_map
							WHERE archive_id = $1
							    AND path <> ALL ($2::text[])
						)SQL",
						std::move( delete_bindings ) )
					.result();

				if ( !records.empty() )
				{
					db::DBBindings map_bindings {};
					map_bindings.bind( archive_id );
					map_bindings.bind( records );
					map_bindings.bind( paths );
					co_await db
						.query(
							//language=postgresql
							R"SQL(
								-- $1: ArchiveID; $2: RecordID[]; $3: matching entry paths.
								-- DBBindings supplies the PostgreSQL type of the record-ID array, so no C++ type-name substitution is needed.
								INSERT INTO archive_map (archive_id, record_id, path)
								SELECT $1,
								       entry.record_id,
								       entry.path
								FROM UNNEST($2, $3::text[]) AS entry (record_id,
								                                      path)
								ON CONFLICT (archive_id,
								    path)
								    DO UPDATE SET record_id = EXCLUDED.record_id;
							)SQL",
							std::move( map_bindings ) )
						.result();
				}

				db::DBBindings archive_metadata_bindings {};
				archive_metadata_bindings.bind( record_id );
				archive_metadata_bindings.bind( archive_id );
				archive_metadata_bindings.bind( archive_metadata.encrypted );
				co_await db
					.query(
						//language=postgresql
						R"SQL(
							INSERT INTO archive_metadata (record_id, archive_id, encrypted)
							    VALUES ($1, $2, $3)
							ON CONFLICT (record_id)
							    DO UPDATE SET
							        encrypted = $3
						)SQL",
						std::move( archive_metadata_bindings ) )
					.result();

				break;
			}
		case SimpleMimeType::ANIMATION:
			{
				const auto& animation_metadata { std::get< MetadataInfoAnimation >( metadata.m_metadata ) };
				db::DBBindings bindings {};
				bindings.bind( record_id );
				bindings.bind( static_cast< std::int32_t >( animation_metadata.width ) );
				bindings.bind( static_cast< std::int32_t >( animation_metadata.height ) );
				bindings.bind( static_cast< std::int32_t >( animation_metadata.frame_count ) );
				bindings.bind( animation_metadata.duration_s );
				bindings.bind( animation_metadata.loops );
				co_await db
					.query(
						//language=postgresql
						R"SQL(
							-- $1: RecordID; $2: width; $3: height; $4: frame count; $5: duration; $6: loops.
							INSERT INTO animation_metadata (record_id, width, height, frame_count, duration, loops)
							VALUES ($1, $2, $3, $4, $5, $6)
							ON CONFLICT (record_id)
							    DO UPDATE SET width       = $2,
							                  height      = $3,
							                  frame_count = $4,
							                  duration    = $5,
							                  loops       = $6;
						)SQL",
						std::move( bindings ) )
					.result();
				break;
			}
		case SimpleMimeType::AUDIO:
			{
				const auto& audio_metadata { std::get< MetadataInfoAudio >( metadata.m_metadata ) };
				db::DBBindings bindings {};
				bindings.bind( record_id );
				bindings.bind( audio_metadata.duration_s );
				bindings.bind( static_cast< std::int32_t >( audio_metadata.bitrate_bps ) );
				bindings.bind( static_cast< SmallInt >( audio_metadata.channels ) );
				bindings.bind( static_cast< std::int32_t >( audio_metadata.sample_rate ) );
				co_await db
					.query(
						//language=postgresql
						R"SQL(
							-- $1: RecordID; $2: duration; $3: bitrate; $4: channels; $5: sample rate.
							INSERT INTO audio_metadata (record_id, duration, bitrate, channels, sample_rate)
							VALUES ($1, $2, $3, $4, $5)
							ON CONFLICT (record_id)
							    DO UPDATE SET duration    = $2,
							                  bitrate     = $3,
							                  channels    = $4,
							                  sample_rate = $5;
						)SQL",
						std::move( bindings ) )
					.result();
				break;
			}
		case SimpleMimeType::NONE:
			break;
	}

	co_return {};
}

runtime::Task< std::expected< MetadataInfo, MetadataError > > parseRecordMetadata(
	const RecordID record_id,
	const MimeID mime_id,
	std::filesystem::path path )
{
	const auto parsers { modules::ModuleLoader::instance().getParserFor( mime_id ) };
	if ( parsers.empty() )
		co_return std::unexpected( MetadataError( 400, std::format( "No parser found for mime id {}", mime_id ) ) );

	const auto& parser { parsers.front() };

	auto input_e { modules::CallInput::forPath( path ) };
	if ( !input_e )
		co_return std::unexpected( MetadataError(
			500, std::format( "Failed to open the file for record {}: {}", record_id, input_e.error() ) ) );

	const auto input { std::make_shared< const modules::CallInput >( std::move( *input_e ) ) };

	const modules::RemoteCallData call_data { .input = input, .mime_id = mime_id, .extra = {}, .depth = 0 };
	auto metadata_e { co_await parser->parseFile( call_data ) };

	if ( !metadata_e )
		co_return std::unexpected( MetadataError(
			500, std::format( "Module failed to parse data for record {}: {}", record_id, metadata_e.error() ) ) );

	co_return std::move( *metadata_e );
}

runtime::Task< std::expected< void, MetadataError > > storeRecordMetadata(
	db::DBContext& db,
	const RecordID record_id,
	const filesystem::ClusterAccess& cluster,
	std::filesystem::path path,
	const MetadataInfo& metadata )
{
	const auto valid_after_parse { cluster.verifySync() };
	if ( !valid_after_parse ) co_return std::unexpected( MetadataError( 503, valid_after_parse.error() ) );

	// Parsing runs outside the transaction; all writes for its result share one connection and commit.
	auto transaction { co_await db.transaction() };
	auto written { co_await writeRecordMetadata( transaction, record_id, metadata ) };
	if ( !written )
	{
		co_await transaction.rollback();
		co_return std::unexpected( std::move( written.error() ) );
	}

	const auto valid_before_commit { cluster.verifySync() };
	if ( !valid_before_commit )
	{
		co_await transaction.rollback();
		co_return std::unexpected( MetadataError( 503, valid_before_commit.error() ) );
	}

	const auto times { filesystem::getFileTimes( path ) };
	if ( times ) co_await db::updateRecordFileTimes( transaction, record_id, *times );
	co_await transaction.commit();

	co_return {};
}

runtime::Task< std::expected< void, MetadataError > > parseAndStoreRecordMetadata(
	db::DBContext& db,
	const RecordID record_id,
	const MimeID mime_id,
	const filesystem::ClusterAccess& cluster,
	std::filesystem::path path )
{
	const auto parsed { co_await parseRecordMetadata( record_id, mime_id, path ) };
	if ( !parsed ) co_return std::unexpected( parsed.error() );

	co_return co_await storeRecordMetadata( db, record_id, cluster, std::move( path ), *parsed );
}
} // namespace idhan::metadata
