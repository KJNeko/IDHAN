#pragma once

#include <QCache>
#include <QHash>

#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>

#include "idhan/IDHANClient.hpp"

namespace idhan::hydrus
{

//! Updated synchronously while preparing tag requests.
struct TagRequestStats
{
	std::size_t cached {};
	std::size_t submitted {};
	std::size_t requests {};
	std::size_t last_size {};
};

struct IdCacheStats
{
	qsizetype estimated_bytes;
	qsizetype entries;
};

// Owned by one filtered PTR run. The ID cache mutex also protects these misses.
template < typename Key >
struct LookupRun
{
	explicit LookupRun( std::uint32_t run_id ) : id( run_id ) {}

	const std::uint32_t id;
	QUrl server;
	QCache< Key, bool > missing { 128 * 1024 * 1024 };
};

namespace detail
{
using TagKey = std::pair< QByteArray, QByteArray >;

inline TagKey cacheKey( const std::pair< std::string, std::string >& tag )
{
	return { QByteArray::fromStdString( tag.first ), QByteArray::fromStdString( tag.second ) };
}

inline QByteArray cacheKey( const std::string& hash )
{
	// SQLite hex() returns uppercase, while PTR hashes can be lowercase.
	return QByteArray::fromStdString( hash ).toLower();
}

// Estimate hash storage, LRU links and allocation overhead in addition to the key text.
inline qsizetype entryCost( const TagKey& key )
{
	return 176 + sizeof( std::uint32_t ) + key.first.size() + key.second.size();
}

inline qsizetype entryCost( const QByteArray& key )
{
	return 152 + sizeof( std::uint32_t ) + key.size();
}

template < typename Key, typename Id >
struct IdCache
{
	struct Entry
	{
		Id id;
		std::uint32_t verified_run;
	};

	std::mutex mutex;
	QUrl server;
	QCache< Key, Entry > ids { 256 * 1024 * 1024 };
	std::weak_ptr< LookupRun< Key > > active_run;

	std::optional< IdCacheStats > tryStats()
	{
		const std::unique_lock lock( mutex, std::try_to_lock );
		if ( !lock ) return std::nullopt;

		return IdCacheStats { ids.totalCost(), ids.size() };
	}
};

inline IdCache< TagKey, TagID >& tagIdCache()
{
	static IdCache< TagKey, TagID > cache;
	return cache;
}

inline IdCache< QByteArray, RecordID >& recordIdCache()
{
	static IdCache< QByteArray, RecordID > cache;
	return cache;
}

template < typename Key, typename Id, typename Input, typename Submit >
QFuture< std::vector< Id > > resolveIds(
	IdCache< Key, Id >& cache,
	const QUrl& server,
	const std::vector< Input >& inputs,
	Submit submit,
	TagRequestStats* stats = nullptr,
	std::shared_ptr< LookupRun< Key > > run = {} )
{
	std::vector< Id > result( inputs.size() );
	std::vector< Input > missing;
	QHash< Key, std::size_t > indices;
	std::vector< std::pair< std::size_t, std::size_t > > positions;

	{
		// QCache updates recency even on reads.
		const std::lock_guard lock( cache.mutex );
		if ( cache.server != server )
		{
			cache.ids.clear();
			cache.server = server;
		}
		if ( run && run->server != server )
		{
			run->missing.clear();
			run->server = server;
		}

		for ( std::size_t i = 0; i < inputs.size(); ++i )
		{
			const auto key = cacheKey( inputs[ i ] );
			// Ordinary lookups accept any ID. Stored-only imports require fresh confirmation.
			const auto* entry = cache.ids.object( key );
			if ( entry && ( !run || entry->verified_run == run->id ) )
			{
				result[ i ] = entry->id;
				continue;
			}

			// Leave the zero placeholder in its original batch position.
			if ( run && run->missing.object( key ) ) continue;

			const auto [ it, inserted ] = indices.tryEmplace( key, missing.size() );
			if ( inserted ) missing.push_back( inputs[ i ] );
			positions.emplace_back( i, it.value() );
		}
	}

	if ( stats )
	{
		stats->cached += inputs.size() - positions.size();
		if ( !missing.empty() )
		{
			++stats->requests;
			stats->submitted += missing.size();
			stats->last_size = missing.size();
		}
	}

	if ( missing.empty() ) return QtFuture::makeReadyValueFuture( std::move( result ) );

	return submit( missing ).then(
		[ &cache,
		  server,
		  run,
		  result = std::move( result ),
		  indices = std::move( indices ),
		  positions = std::move( positions ) ]( const std::vector< Id >& ids ) mutable
		{
			// The client validates the response count before completing the future.
			for ( const auto& [ output, input ] : positions ) result[ output ] = ids[ input ];

			const std::lock_guard lock( cache.mutex );
			if ( cache.server == server )
			{
				for ( const auto& [ key, index ] : indices.asKeyValueRange() )
				{
					if ( ids[ index ] == 0 )
					{
						if ( run && run->server == server )
							run->missing.insert( key, new bool( true ), entryCost( key ) );
						continue;
					}

					if ( run && run->server == server ) run->missing.remove( key );
					if ( !run && cache.ids.contains( key ) ) continue;
					using Entry = typename IdCache< Key, Id >::Entry;
					cache.ids.insert( key, new Entry { ids[ index ], run ? run->id : 0 }, entryCost( key ) );
				}
			}
			return std::move( result );
		} );
}

} // namespace detail

inline std::optional< IdCacheStats > tryTagCacheStats()
{
	return detail::tagIdCache().tryStats();
}

inline std::shared_ptr< LookupRun< QByteArray > > startStoredRecordRun( std::uint32_t id )
{
	auto run = std::make_shared< LookupRun< QByteArray > >( id );
	auto& cache = detail::recordIdCache();
	const std::lock_guard lock( cache.mutex );
	cache.active_run = run;
	return run;
}

struct HashCacheStats
{
	IdCacheStats records;
	std::optional< IdCacheStats > missing;
};

inline std::optional< HashCacheStats > tryHashCacheStats()
{
	auto& cache = detail::recordIdCache();
	const std::unique_lock lock( cache.mutex, std::try_to_lock );
	if ( !lock ) return std::nullopt;

	HashCacheStats stats { { cache.ids.totalCost(), cache.ids.size() }, std::nullopt };
	if ( const auto run = cache.active_run.lock() )
		stats.missing = IdCacheStats { run->missing.totalCost(), run->missing.size() };
	return stats;
}

inline QFuture< std::vector< TagID > > resolveTags(
	IDHANClient& client,
	const std::vector< std::pair< std::string, std::string > >& tags,
	TagRequestStats* stats = nullptr,
	bool lookup_only = false )
{
	return detail::resolveIds(
		detail::tagIdCache(),
		client.getBaseUrl(),
		tags,
		[ &client, lookup_only ]( const auto& missing )
		{ return lookup_only ? client.lookupTags( missing ) : client.createTags( missing ); },
		stats );
}

inline QFuture< std::vector< RecordID > > resolveRecords(
	IDHANClient& client,
	const std::vector< std::string >& hashes,
	const std::shared_ptr< LookupRun< QByteArray > >& stored_run = {} )
{
	return detail::resolveIds(
		detail::recordIdCache(),
		client.getBaseUrl(),
		hashes,
		[ &client, stored_run ]( const auto& missing )
		{ return stored_run ? client.storedRecords( missing ) : client.createRecords( missing ); },
		nullptr,
		stored_run );
}

} // namespace idhan::hydrus
