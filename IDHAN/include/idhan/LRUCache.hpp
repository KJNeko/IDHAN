#pragma once

#include <cstddef>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <utility>

#include "idhan/CacheStats.hpp"

namespace idhan
{

struct UnitCost
{
	constexpr std::size_t operator()( const auto&, const auto& ) const noexcept { return 1; }
};

// Capacity counts entries by default. A custom cost function can charge in bytes
// or other units. Lookups return copies so eviction cannot invalidate a result.
template < typename Key, typename Value, typename Cost = UnitCost, typename Hash = std::hash< Key > >
class LRUCache
{
	struct Entry
	{
		// Map keys have stable addresses across rehashes.
		const Key* key;
		Value value;
		std::size_t cost;
	};

	using Recency = std::list< Entry >;
	using Index = std::unordered_map< Key, typename Recency::iterator, Hash >;

	std::mutex m_mutex {};
	Index m_index {};
	Recency m_entries {};
	const std::size_t m_capacity;
	std::size_t m_used {};
	std::size_t m_generation {};
	caching::CacheCounters m_counters {};
	[[no_unique_address]] Cost m_cost;

  public:

	explicit LRUCache( const std::size_t capacity, Cost cost = {} ) :
	  m_capacity( capacity ),
	  m_cost( std::move( cost ) )
	{}

	[[nodiscard]] caching::CacheStats stats()
	{
		std::lock_guard lock { m_mutex };
		return { m_index.size(), m_used, m_capacity, m_counters };
	}

	[[nodiscard]] std::optional< Value > lookup( const Key& key )
	{
		return lookupIf( key, []( const Value& ) { return true; } );
	}

	// Check freshness under the lock so expired entries count as misses.
	[[nodiscard]] std::optional< Value > lookupIf( const Key& key, auto is_fresh )
	{
		std::lock_guard lock { m_mutex };
		const auto it { m_index.find( key ) };
		if ( it == m_index.end() || !is_fresh( std::as_const( it->second->value ) ) )
		{
			++m_counters.misses;
			return std::nullopt;
		}

		++m_counters.hits;

		m_entries.splice( m_entries.begin(), m_entries, it->second );
		return it->second->value;
	}

	// Capture before an asynchronous load to prevent stale inserts after an erase.
	[[nodiscard]] std::size_t generation()
	{
		std::lock_guard lock { m_mutex };
		return m_generation;
	}

	void erase( const Key& key )
	{
		std::lock_guard lock { m_mutex };
		++m_generation;
		const auto it { m_index.find( key ) };
		if ( it == m_index.end() ) return;

		m_used -= it->second->cost;
		m_entries.erase( it->second );
		m_index.erase( it );
	}

	void insert( Key key, Value value, std::optional< std::size_t > generation = std::nullopt )
	{
		if ( m_capacity == 0 ) return;
		std::lock_guard lock { m_mutex };
		if ( generation && *generation != m_generation ) return;

		const auto [ it, inserted ] { m_index.try_emplace( std::move( key ) ) };
		try
		{
			const std::size_t cost { m_cost( it->first, value ) };
			if ( cost == 0 || cost > m_capacity )
			{
				// An uncacheable replacement must not leave the previous value visible.
				if ( !inserted )
				{
					m_used -= it->second->cost;
					m_entries.erase( it->second );
				}
				m_index.erase( it );
				return;
			}

			m_entries.emplace_front( std::addressof( it->first ), std::move( value ), cost );
		}
		catch ( ... )
		{
			if ( inserted ) m_index.erase( it );
			throw;
		}

		if ( !inserted )
		{
			m_used -= it->second->cost;
			m_entries.erase( it->second );
		}
		else
			++m_counters.insertions;
		it->second = m_entries.begin();

		const auto cost { m_entries.front().cost };
		while ( m_used > m_capacity - cost )
		{
			const auto& oldest { m_entries.back() };
			m_index.erase( *oldest.key );
			m_used -= oldest.cost;
			m_entries.pop_back();
			++m_counters.evictions;
		}
		m_used += cost;
	}
};

} // namespace idhan
