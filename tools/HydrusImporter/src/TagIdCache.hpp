#pragma once

#include <QCache>
#include <QHash>

#include <mutex>

#include "idhan/IDHANClient.hpp"

namespace idhan::hydrus
{

inline QFuture< std::vector< TagID > > resolveTags(
	IDHANClient& client,
	const std::vector< std::pair< std::string, std::string > >& tags )
{
	using Key = std::pair< QByteArray, QByteArray >;

	struct Cache
	{
		std::mutex mutex;
		QUrl server;
		QCache< Key, TagID > ids { 256 * 1024 * 1024 };
	};

	static Cache cache;

	const auto server = client.getBaseUrl();
	std::vector< TagID > result( tags.size() );
	std::vector< std::pair< std::string, std::string > > missing;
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

		for ( std::size_t i = 0; i < tags.size(); ++i )
		{
			const auto& [ ns, subtag ] = tags[ i ];
			const Key key { QByteArray::fromStdString( ns ), QByteArray::fromStdString( subtag ) };
			if ( const auto* id = cache.ids.object( key ) )
			{
				result[ i ] = *id;
				continue;
			}

			const auto [ it, inserted ] = indices.tryEmplace( key, missing.size() );
			if ( inserted ) missing.push_back( tags[ i ] );
			positions.emplace_back( i, it.value() );
		}
	}

	if ( missing.empty() ) return QtFuture::makeReadyValueFuture( std::move( result ) );

	return client.createTags( missing ).then(
		[ server,
		  result = std::move( result ),
		  indices = std::move( indices ),
		  positions = std::move( positions ) ]( const std::vector< TagID >& ids ) mutable
		{
			// createTags validates the response count before completing the future.
			for ( const auto& [ output, input ] : positions ) result[ output ] = ids[ input ];

			const std::lock_guard lock( cache.mutex );
			if ( cache.server == server )
			{
				for ( const auto& [ key, index ] : indices.asKeyValueRange() )
				{
					// Estimate hash storage, LRU links and allocation overhead in addition to UTF-8 text.
					constexpr qsizetype overhead = 176;
					const auto cost = overhead + key.first.size() + key.second.size();
					cache.ids.insert( key, new TagID( ids[ index ] ), cost );
				}
			}
			return std::move( result );
		} );
}

} // namespace idhan::hydrus
