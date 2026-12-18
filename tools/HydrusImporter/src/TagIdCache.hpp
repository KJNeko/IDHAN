#pragma once

#include <QCache>
#include <QHash>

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
	return 176 + key.first.size() + key.second.size();
}

inline qsizetype entryCost( const QByteArray& key )
{
	return 152 + key.size();
}

template < typename Key, typename Id >
struct IdCache
{
	std::mutex mutex;
	QUrl server;
	QCache< Key, Id > ids { 256 * 1024 * 1024 };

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
	TagRequestStats* stats = nullptr )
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

		for ( std::size_t i = 0; i < inputs.size(); ++i )
		{
			const auto key = cacheKey( inputs[ i ] );
			if ( const auto* id = cache.ids.object( key ) )
			{
				result[ i ] = *id;
				continue;
			}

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
					cache.ids.insert( key, new Id( ids[ index ] ), entryCost( key ) );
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

inline std::optional< IdCacheStats > tryHashCacheStats()
{
	return detail::recordIdCache().tryStats();
}

inline QFuture< std::vector< TagID > > resolveTags(
	IDHANClient& client,
	const std::vector< std::pair< std::string, std::string > >& tags,
	TagRequestStats* stats = nullptr )
{
	return detail::resolveIds(
		detail::tagIdCache(),
		client.getBaseUrl(),
		tags,
		[ &client ]( const auto& missing ) { return client.createTags( missing ); },
		stats );
}

inline QFuture< std::vector< RecordID > > resolveRecords(
	IDHANClient& client,
	const std::vector< std::string >& hashes )
{
	return detail::resolveIds(
		detail::recordIdCache(),
		client.getBaseUrl(),
		hashes,
		[ &client ]( const auto& missing ) { return client.createRecords( missing ); } );
}

} // namespace idhan::hydrus
