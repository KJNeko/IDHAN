#include "ptr/flatten/TagUsageSet.hpp"

#include <bit>

namespace idhan::hydrus::ptr
{

TagUsageSet::TagUsageSet( const std::uint32_t capacity ) :
  m_capacity( capacity ),
  m_words( ( static_cast< std::size_t >( capacity ) + BITS_PER_WORD - 1 ) / BITS_PER_WORD )
{}

void TagUsageSet::mark( const std::uint32_t tag_id ) noexcept
{
	if ( tag_id >= m_capacity ) return;

	const auto word = static_cast< std::size_t >( tag_id ) / BITS_PER_WORD;
	const auto bit = std::uint64_t { 1 } << ( tag_id % BITS_PER_WORD );

	m_words[ word ].fetch_or( bit, std::memory_order_relaxed );
}

bool TagUsageSet::contains( const std::uint32_t tag_id ) const noexcept
{
	if ( tag_id >= m_capacity ) return false;
	const auto bits = m_words[ tag_id / BITS_PER_WORD ].load( std::memory_order_relaxed );
	return ( bits & ( std::uint64_t { 1 } << ( tag_id % BITS_PER_WORD ) ) ) != 0;
}

std::uint64_t TagUsageSet::count() const noexcept
{
	std::uint64_t total { 0 };
	for ( const auto& word : m_words )
		total += static_cast< std::uint64_t >( std::popcount( word.load( std::memory_order_relaxed ) ) );
	return total;
}

} // namespace idhan::hydrus::ptr
