#pragma once

#include <algorithm>
#include <array>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <span>
#include <vector>

#include "idhan/CacheStats.hpp"

namespace idhan::caching
{

// Set-associative LRU for positive database IDs. Each bucket stores only IDs,
// most recent first. A collision can evict an ID early, never produce a false hit.
template < std::integral ID >
class LRUSet
{
	static_assert( sizeof( ID ) <= sizeof( std::uint32_t ) );
	using Bucket = std::array< ID, 16 >;

	const std::size_t m_bucket_count;
	std::vector< Bucket > m_buckets {};
	std::size_t m_entries {};
	CacheCounters m_counters {};
	std::mutex m_mutex {};

	bool touch( const ID id, const bool insert_on_miss )
	{
		if ( id <= 0 || m_bucket_count == 0 ) return false;
		// Reading stats for a cold cache must not allocate the whole ID table.
		if ( m_buckets.empty() )
		{
			if ( !insert_on_miss ) return false;
			m_buckets.resize( m_bucket_count );
		}

		// Spread sequential IDs across buckets, including non-power-of-two budgets.
		const std::uint32_t hash { static_cast< std::uint32_t >( id ) * 0x9e3779b9u };
		auto& bucket { m_buckets[ ( std::uint64_t { hash } * m_buckets.size() ) >> 32 ] };
		auto position { std::ranges::find( bucket, id ) };
		const bool found { position != bucket.end() };
		if ( !found )
		{
			if ( !insert_on_miss ) return false;
			position = bucket.end() - 1;
			++m_counters.insertions;
			if ( *position == 0 )
				++m_entries;
			else
				++m_counters.evictions;
		}

		std::move_backward( bucket.begin(), position, position + 1 );
		bucket.front() = id;
		return found;
	}

	bool lookup( const ID id )
	{
		const bool found { touch( id, false ) };
		if ( found )
			++m_counters.hits;
		else
			++m_counters.misses;
		return found;
	}

  public:

	explicit LRUSet( const std::size_t bytes ) : m_bucket_count( bytes / sizeof( Bucket ) ) {}

	[[nodiscard]] CacheStats stats()
	{
		std::lock_guard lock { m_mutex };
		return { m_entries,
		         m_entries * sizeof( ID ),
		         m_bucket_count * sizeof( Bucket ),
		         m_counters,
		         m_buckets.capacity() * sizeof( Bucket ) };
	}

	[[nodiscard]] bool contains( const ID id )
	{
		std::lock_guard lock { m_mutex };
		return lookup( id );
	}

	void insert( const ID id )
	{
		std::lock_guard lock { m_mutex };
		touch( id, true );
	}

	void insertAll( std::span< const ID > ids )
	{
		std::lock_guard lock { m_mutex };
		for ( const auto id : ids ) touch( id, true );
	}

	void removeKnown( std::vector< ID >& ids )
	{
		std::lock_guard lock { m_mutex };
		std::erase_if( ids, [ this ]( const ID id ) { return lookup( id ); } );
	}
};

} // namespace idhan::caching
