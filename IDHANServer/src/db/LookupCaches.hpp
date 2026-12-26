#pragma once

#include <chrono>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>

#include "Config.hpp"
#include "IDHANTypes.hpp"
#include "idhan/LRUCache.hpp"
#include "idhan/SHA256.hpp"

namespace idhan::db::cache
{
inline std::size_t budget( std::string_view name, std::int64_t default_kb )
{
	auto kb { config::getSilentDefault< std::int64_t >( "cache", name, default_kb ) };
	if ( kb < 0 || static_cast< std::uint64_t >( kb ) > std::numeric_limits< std::size_t >::max() / 1024 )
	{
		log::warn( "Invalid cache.{} size, using {} KB", name, default_kb );
		kb = default_kb;
	}
	return static_cast< std::size_t >( kb ) * 1024;
}

struct Namespace
{
	NamespaceID id;
	std::string name;
};

struct Mime
{
	std::string name;
	std::string best_extension;
};

struct EstimatedBytes
{
	static std::size_t extra( const auto& ) { return 0; }

	static std::size_t extra( const std::string& text ) { return text.capacity() + 1; }

	static std::size_t extra( const Mime& mime ) { return extra( mime.name ) + extra( mime.best_extension ); }

	static std::size_t extra( const Namespace& ns ) { return extra( ns.name ); }

	std::size_t operator()( const auto& key, const auto& value ) const
	{
		// Estimate list and hash nodes, bucket storage and allocation overhead.
		constexpr auto overhead { 12 * sizeof( void* ) };
		return sizeof( key ) + sizeof( value ) + extra( key ) + extra( value ) + overhead;
	}
};

template < typename Key, typename Value >
using Cache = LRUCache< Key, Value, EstimatedBytes >;

[[nodiscard]] caching::CacheStats recordIdStats();

inline auto& authKeys()
{
	static Cache< SHA256, std::chrono::steady_clock::time_point > cache { budget( "auth_keys_kb", 64 ) };
	return cache;
}

inline auto& recordHashes()
{
	static Cache< RecordID, SHA256 > cache { budget( "record_hashes_kb", 65536 ) };
	return cache;
}

inline auto& namespaceNames()
{
	static Cache< NamespaceID, std::string > cache { budget( "namespace_names_kb", 1024 ) };
	return cache;
}

inline auto& mimes()
{
	static Cache< MimeID, Mime > cache { budget( "mime_kb", 64 ) };
	return cache;
}

inline auto& tagIds()
{
	static Cache< std::string, TagID > cache { budget( "tag_ids_kb", 65536 ) };
	return cache;
}

inline auto& tagNames()
{
	static Cache< TagID, std::string > cache { budget( "tag_names_kb", 65536 ) };
	return cache;
}

inline auto& namespaces()
{
	static Cache< std::string, Namespace > cache { budget( "namespaces_kb", 4096 ) };
	return cache;
}

inline auto& tagDomains()
{
	static Cache< TagDomainID, std::string > cache { budget( "tag_domains_kb", 1024 ) };
	return cache;
}
} // namespace idhan::db::cache
