#include "collectRecordInfo.hpp"

#include <algorithm>
#include <bitset>
#include <format>
#include <optional>
#include <span>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "db/LookupCaches.hpp"
#include "idhan/SHA256.hpp"
#include "logging/log.hpp"

namespace idhan::httpapi::metadata
{

[[nodiscard]] static std::string_view subsamplingName( const std::uint16_t subsampling )
{
	switch ( subsampling )
	{
		case 1:
			return "greyscale";
		case 2:
			return "4:4:4";
		case 3:
			return "4:2:2";
		case 4:
			return "4:4:0";
		case 5:
			return "4:2:0";
		default:
			return "";
	}
}

[[nodiscard]] static std::string_view simpleTypeName( const SimpleMimeType type )
{
	switch ( type )
	{
		case SimpleMimeType::IMAGE_TYPE:
			return "image";
		case SimpleMimeType::VIDEO:
			return "video";
		case SimpleMimeType::ANIMATION:
			return "animation";
		case SimpleMimeType::AUDIO:
			return "audio";
		case SimpleMimeType::ARCHIVE:
			return "archive";
		case SimpleMimeType::IMAGE_PROJECT:
			return "image_project";
		case SimpleMimeType::NONE:
			[[fallthrough]];
		default:
			return "none";
	}
}

static runtime::Task<> fillImageMetadata( db::DBContext& db, RecordInfoEntry& entry )
{
	db::DBBindings bindings {};
	bindings.bind( entry.record_id );

	const auto rows {
		co_await db
			.query(
				//language=postgresql
				R"SQL(
					SELECT
					    width,
					    height,
					    channels,
					    phash,
					    has_exif,
					    has_gps,
					    has_xmp,
					    has_iptc,
					    has_icc_profile,
					    lossless,
					    quality,
					    subsampling,
					    progressive,
					    comment
					FROM image_metadata
					WHERE record_id = $1
				)SQL",
				std::move( bindings ) )
			.rows<
				std::uint32_t,
				std::uint32_t,
				std::uint16_t,
				std::optional< std::bitset< 64 > >,
				std::optional< bool >,
				std::optional< bool >,
				std::optional< bool >,
				std::optional< bool >,
				std::optional< bool >,
				std::optional< bool >,
				std::optional< std::uint16_t >,
				std::optional< std::uint16_t >,
				std::optional< bool >,
				std::optional< std::string > >()
	};

	if ( rows.empty() ) co_return;

	const auto& [ width, height, channels, phash, has_exif, has_gps, has_xmp, has_iptc, has_icc_profile, lossless, quality, subsampling, progressive, comment ] {
		rows.row( 0 )
	};
	entry.width = width;
	entry.height = height;
	entry.channels = channels;

	entry.has_exif = has_exif;
	entry.has_gps = has_gps;
	entry.has_xmp = has_xmp;
	entry.has_iptc = has_iptc;
	entry.has_icc_profile = has_icc_profile;
	entry.lossless = lossless;
	if ( quality ) entry.quality = *quality;
	entry.progressive = progressive;
	entry.comment = comment;

	if ( subsampling )
	{
		const auto name { subsamplingName( *subsampling ) };
		if ( !name.empty() ) entry.chroma_subsampling = std::string { name };
	}

	if ( phash ) entry.phash_hex = std::format( "{:016x}", phash->to_ullong() );
}

static runtime::Task<> fillVideoMetadata( db::DBContext& db, RecordInfoEntry& entry )
{
	db::DBBindings bindings {};
	bindings.bind( entry.record_id );

	const auto rows {
		co_await db
			.query(
				//language=postgresql
				R"SQL(
					SELECT
					    width,
					    height,
					    duration,
					    framerate,
					    bitrate,
					    has_audio
					FROM video_metadata
					WHERE record_id = $1
				)SQL",
				std::move( bindings ) )
			.rows< std::uint32_t, std::uint32_t, double, double, std::uint32_t, bool >()
	};

	if ( rows.empty() ) co_return;

	const auto& [ width, height, duration, framerate, bitrate, has_audio ] { rows.row( 0 ) };
	entry.width = width;
	entry.height = height;
	entry.duration = duration;
	entry.framerate = framerate;
	entry.bitrate = bitrate;
	entry.has_audio = has_audio;
}

static runtime::Task<> fillImageProjectMetadata( db::DBContext& db, RecordInfoEntry& entry )
{
	db::DBBindings bindings {};
	bindings.bind( entry.record_id );

	const auto rows {
		co_await db
			.query(
				//language=postgresql
				R"SQL(
					SELECT
					    width,
					    height,
					    channels,
					    layers
					FROM image_project_metadata
					WHERE record_id = $1
				)SQL",
				std::move( bindings ) )
			.rows< std::uint32_t, std::uint32_t, std::uint16_t, std::uint16_t >()
	};

	if ( rows.empty() ) co_return;

	const auto& [ width, height, channels, layers ] { rows.row( 0 ) };
	entry.width = width;
	entry.height = height;
	entry.channels = channels;
	entry.layers = layers;
}

static runtime::Task<> fillAudioMetadata( db::DBContext& db, RecordInfoEntry& entry )
{
	db::DBBindings bindings {};
	bindings.bind( entry.record_id );

	const auto rows {
		co_await db
			.query(
				//language=postgresql
				R"SQL(
					SELECT
					    duration,
					    bitrate,
					    channels,
					    sample_rate
					FROM audio_metadata
					WHERE record_id = $1
				)SQL",
				std::move( bindings ) )
			.rows< double, std::uint32_t, std::uint16_t, std::uint32_t >()
	};

	if ( rows.empty() ) co_return;

	const auto& [ duration, bitrate, channels, sample_rate ] { rows.row( 0 ) };
	entry.duration = duration;
	entry.bitrate = bitrate;
	entry.channels = channels;
	entry.sample_rate = sample_rate;
}

static runtime::Task<> fillAnimationMetadata( db::DBContext& db, RecordInfoEntry& entry )
{
	db::DBBindings bindings {};
	bindings.bind( entry.record_id );

	const auto rows {
		co_await db
			.query(
				//language=postgresql
				R"SQL(
					SELECT
					    width,
					    height,
					    frame_count,
					    duration,
					    loops
					FROM animation_metadata
					WHERE record_id = $1
				)SQL",
				std::move( bindings ) )
			.rows< std::uint32_t, std::uint32_t, std::uint32_t, double, bool >()
	};

	if ( rows.empty() ) co_return;

	const auto& [ width, height, frame_count, duration, loops ] { rows.row( 0 ) };
	entry.width = width;
	entry.height = height;
	entry.frame_count = frame_count;
	entry.duration = duration;
	entry.loops = loops;
}

static runtime::Task<> fillArchiveMetadata( db::DBContext& db, RecordInfoEntry& entry )
{
	db::DBBindings bindings {};
	bindings.bind( entry.record_id );

	const auto rows {
		co_await db
			.query(
				//language=postgresql
				R"SQL(
					SELECT
					    am.archive_id,
					    am.encrypted,
					    count(map.record_id) AS file_count
					FROM archive_metadata am
					    LEFT JOIN archive_map map ON map.archive_id = am.archive_id
					WHERE am.record_id = $1
					GROUP BY
					    am.archive_id,
					    am.encrypted
				)SQL",
				std::move( bindings ) )
			.rows< ArchiveID, bool, std::int64_t >()
	};

	if ( rows.empty() ) co_return;

	const auto& [ archive_id, encrypted, file_count ] { rows.row( 0 ) };
	entry.archive_id = archive_id;
	entry.encrypted = encrypted;
	entry.file_count = file_count;
}

static runtime::Task< std::vector< RecordTag > > collectTags( db::DBContext& db, RecordID id )
{
	db::DBBindings bindings {};
	bindings.bind( id );

	const auto rows {
		co_await db
			.query(
				//language=postgresql
				R"SQL(
					SELECT DISTINCT
					    d.domain_name,
					    t.tag_text
					FROM active_tag_mappings_final m
					    JOIN tags t ON t.tag_id = m.tag_id
					    JOIN tag_domains d ON d.tag_domain_id = m.tag_domain_id
					WHERE m.record_id = $1
					ORDER BY
					    d.domain_name,
					    t.tag_text
				)SQL",
				std::move( bindings ) )
			.rows< std::string, std::string >()
	};

	std::vector< RecordTag > tags;
	tags.reserve( rows.size() );
	for ( auto [ domain, text ] : rows ) tags.push_back( { std::move( domain ), std::move( text ) } );
	co_return tags;
}

runtime::Task< RecordTags > collectBatchTags( db::DBContext& db, const std::vector< RecordID >& ids )
{
	RecordTags result {};
	if ( ids.empty() ) co_return result;
	if ( ids.size() == 1 )
	{
		result.emplace( ids.front(), co_await collectTags( db, ids.front() ) );
		co_return result;
	}

	db::DBBindings mappings {};
	mappings.bind( ids );
	const auto groups {
		co_await db
			.query(
				R"SQL(
					SELECT g.record_id, d.domain_name, g.tag_ids
					FROM (
					    SELECT record_id, tag_domain_id, array_agg(tag_id) AS tag_ids
					    FROM active_tag_mappings_final
					    WHERE record_id = ANY($1::bigint[])
					    GROUP BY record_id, tag_domain_id
					) g JOIN tag_domains d USING (tag_domain_id)
					ORDER BY d.domain_name
				)SQL",
				std::move( mappings ) )
			.rows< RecordID, std::string, std::vector< TagID > >()
	};
	if ( groups.empty() ) co_return result;

	struct Group
	{
		RecordID id;
		std::string domain;
		std::vector< TagID > tag_ids;
	};

	auto& cache { db::cache::tagNames() };
	std::unordered_map< TagID, std::optional< std::string > > dictionary {};
	std::vector< TagID > missing {};
	std::vector< Group > ordered {};
	ordered.reserve( groups.size() );
	for ( auto [ id, domain, tag_ids ] : groups )
	{
		std::ranges::sort( tag_ids );
		for ( const auto tag : tag_ids )
		{
			auto [ it, inserted ] { dictionary.try_emplace( tag ) };
			if ( !inserted ) continue;

			it->second = cache.lookup( tag );
			if ( !it->second ) missing.push_back( tag );
		}
		ordered.push_back( { id, std::move( domain ), std::move( tag_ids ) } );
	}

	if ( !missing.empty() )
	{
		db::DBBindings names {};
		names.bind( missing );
		const auto rows {
			co_await db
				.query( "SELECT tag_id, tag_text FROM tags WHERE tag_id = ANY($1::bigint[])", std::move( names ) )
				.rows< TagID, std::string >()
		};
		for ( auto [ tag, text ] : rows )
		{
			cache.insert( tag, text );
			dictionary.at( tag ) = std::move( text );
		}
	}

	// Different IDs can render as the same text within a record and domain.
	std::unordered_set< std::string_view > seen {};
	for ( const auto& [ id, domain, tag_ids ] : ordered )
	{
		seen.clear();
		auto& tags { result[ id ] };
		tags.reserve( tags.size() + tag_ids.size() );
		for ( const auto tag : tag_ids )
		{
			const auto& text { dictionary.at( tag ) };
			if ( text && seen.insert( *text ).second ) tags.push_back( { domain, *text } );
		}
	}
	co_return result;
}

runtime::Task< std::optional< RecordInfoEntry > > collectRecordInfo( const RecordID record_id, db::DBContext& db )
{
	auto entry = co_await collectRecordFields( record_id, db );
	if ( entry ) entry->tags = co_await collectTags( db, record_id );
	co_return entry;
}

runtime::Task< std::optional< RecordInfoEntry > > collectRecordFields( const RecordID record_id, db::DBContext& db )
{
	db::DBBindings bindings {};
	bindings.bind( record_id );

	const auto rows {
		co_await db
			.query(
				//language=postgresql
				R"SQL(
					SELECT
					    r.sha256,
					    fi.size,
					    fi.mime_id,
					    m.name,
					    m.best_extension,
					    (EXTRACT(EPOCH FROM fi.file_mtime) * 1000000)::BIGINT AS file_mtime,
					    (EXTRACT(EPOCH FROM fi.file_ctime) * 1000000)::BIGINT AS file_ctime,
					    (EXTRACT(EPOCH FROM fi.cluster_store_time) * 1000000)::BIGINT AS imported_at,
					    md.simple_mime_type,
					    md.json::text AS json,
					    ARRAY(
					        SELECT DISTINCT archive_id
					        FROM archive_map am
					        WHERE am.record_id = r.record_id
					        ORDER BY archive_id
					    ),
					    ARRAY(
					        SELECT log.subscription_id FROM subscriptions_log AS log
					        WHERE log.record_id = r.record_id AND log.subscription_id IS NOT NULL
					        UNION
					        SELECT s.subscription_id FROM session_url_records AS result
					        JOIN session_urls_status AS work USING (session_url_id)
					        JOIN subscriptions AS s ON s.session_id = work.session_id
					        WHERE result.record_id = r.record_id
					        ORDER BY subscription_id
					    ),
					    ARRAY(
					        SELECT url
					        FROM url_mappings um
					        JOIN urls USING (url_id)
					        WHERE um.record_id = r.record_id
					        ORDER BY url
					    )
					FROM records r
					    LEFT JOIN file_info fi ON fi.record_id = r.record_id
					    LEFT JOIN mime m ON m.mime_id = fi.mime_id
					    LEFT JOIN metadata md ON md.record_id = r.record_id
					WHERE r.record_id = $1
				)SQL",
				std::move( bindings ) )
			.rows<
				std::span< const std::byte >,
				std::optional< std::int64_t >,
				std::optional< MimeID >,
				std::optional< std::string >,
				std::optional< std::string >,
				std::optional< std::int64_t >,
				std::optional< std::int64_t >,
				std::optional< std::int64_t >,
				std::optional< std::uint16_t >,
				std::optional< std::string >,
				std::vector< ArchiveID >,
				std::vector< SubscriptionID >,
				std::vector< std::string > >()
	};

	if ( rows.empty() ) co_return std::nullopt;

	auto
		[ hash,
		  size,
		  mime_id,
		  mime_name,
		  extension,
		  modified,
		  created,
		  imported,
		  simple_type,
		  json,
		  archives,
		  subscriptions,
		  urls ] { rows.row( 0 ) };
	RecordInfoEntry entry {};
	entry.record_id = record_id;
	entry.sha256_hex = SHA256::fromBuffer( hash ).hex();
	entry.size = size;
	entry.file_mtime = modified;
	entry.file_ctime = created;
	entry.imported_at = imported;
	entry.archive_ids = std::move( archives );
	entry.subscription_ids = std::move( subscriptions );
	entry.urls = std::move( urls );

	if ( mime_id )
	{
		entry.mime = std::move( mime_name );
		entry.extension = std::move( extension );
		entry.parsed = simple_type.has_value();
	}

	if ( mime_id && simple_type )
	{
		const auto type { static_cast< SimpleMimeType >( *simple_type ) };
		entry.simple_type = std::string { simpleTypeName( type ) };
		entry.extra_json = std::move( json );

		switch ( type )
		{
			case SimpleMimeType::IMAGE_TYPE:
				co_await fillImageMetadata( db, entry );
				break;
			case SimpleMimeType::VIDEO:
				co_await fillVideoMetadata( db, entry );
				break;
			case SimpleMimeType::IMAGE_PROJECT:
				co_await fillImageProjectMetadata( db, entry );
				break;
			case SimpleMimeType::AUDIO:
				co_await fillAudioMetadata( db, entry );
				break;
			case SimpleMimeType::ANIMATION:
				co_await fillAnimationMetadata( db, entry );
				break;
			case SimpleMimeType::ARCHIVE:
				co_await fillArchiveMetadata( db, entry );
				break;
			case SimpleMimeType::NONE:
				break;
			default:
				log::warn( "Record {} has an unrecognised simple mime type {}", record_id, *simple_type );
		}
	}

	co_return entry;
}

} // namespace idhan::httpapi::metadata
