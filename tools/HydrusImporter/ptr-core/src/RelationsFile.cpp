#include "ptr/flatten/RelationsFile.hpp"

#include <algorithm>
#include <format>
#include <fstream>
#include <ranges>
#include <stdexcept>
#include <string>
#include <utility>

namespace idhan::hydrus::ptr
{

template < typename T >
void appendPod( std::vector< std::byte >& out, const T& value )
{
	const auto* const bytes = reinterpret_cast< const std::byte* >( &value );
	out.insert( out.end(), bytes, bytes + sizeof( T ) );
}

bool relationLess( const RelationEvent& x, const RelationEvent& y )
{
	if ( x.a != y.a ) return x.a < y.a;
	if ( x.b != y.b ) return x.b < y.b;
	if ( x.update_index != y.update_index ) return x.update_index < y.update_index;
	return x.op < y.op;
}

std::vector< CollapsedRelation > collapseRelations( std::vector< RelationEvent > events, RelationKind kind )
{
	std::ranges::sort( events, relationLess );

	std::vector< CollapsedRelation > out;

	const auto sameSource = []( const auto& x, const auto& y ) { return x.a == y.a; };
	const auto sameTarget = []( const auto& x, const auto& y ) { return x.b == y.b; };
	for ( const auto source : events | std::views::chunk_by( sameSource ) )
	{
		// Replacing an alias retires the old target even if the replacement is later deleted.
		// Keep removals for every retired pair so existing domains can be updated too.
		std::uint16_t latest_add {};
		if ( kind == RelationKind::Alias )
			for ( const auto& event : source )
				if ( static_cast< EventOp >( event.op ) == EventOp::Add )
					latest_add = std::max( latest_add, event.update_index );

		const auto first = out.size();
		for ( const auto pair : source | std::views::chunk_by( sameTarget ) )
		{
			// Delete sorts last for a pair at the same update index.
			const auto& last = pair.back();
			auto op = static_cast< EventOp >( last.op );
			if ( kind == RelationKind::Alias && op == EventOp::Add )
			{
				if ( last.update_index < latest_add )
					op = EventOp::Delete;
				else
				{
					// For simultaneous adds retain the highest target ID, as in the prior batch order.
					for ( auto i = first; i < out.size(); ++i ) out[ i ].op = EventOp::Delete;
				}
			}
			out.push_back( { last.a, last.b, op } );
		}
	}

	return out;
}

RelationsFileStats writeRelationsFile(
	const std::filesystem::path& path,
	const std::vector< CollapsedRelation >& parents,
	const std::vector< CollapsedRelation >& siblings,
	const TagLookup& lookup,
	TagUsageSet& usage )
{
	RelationsFileStats stats {};

	const auto encode = [ & ]( const std::vector< CollapsedRelation >& list, std::uint64_t& counter )
	{
		std::vector< CollapsedRelation > out;
		out.reserve( list.size() );
		for ( const auto& relation : list )
		{
			if ( !lookup( relation.a ) || !lookup( relation.b ) )
			{
				++stats.missing_definitions;
				continue;
			}
			usage.mark( relation.a );
			usage.mark( relation.b );
			out.push_back( relation );
			++counter;
		}
		return out;
	};

	const auto encoded_parents = encode( parents, stats.parents );
	const auto encoded_siblings = encode( siblings, stats.siblings );

	std::vector< std::byte > body;

	appendPod( body, static_cast< std::uint32_t >( encoded_parents.size() ) );
	appendPod( body, static_cast< std::uint32_t >( encoded_siblings.size() ) );

	for ( const auto* const list : { &encoded_parents, &encoded_siblings } )
	{
		for ( const auto& record : *list )
		{
			appendPod( body, record.a );
			appendPod( body, record.b );
			appendPod( body, static_cast< std::uint8_t >( record.op ) );
		}
	}

	const auto compressed = compressPayload( body );

	ChunkHeader header {};
	header.magic = RELATIONS_MAGIC;
	header.version = CHUNK_FORMAT_VERSION;
	header.body_size = body.size();
	header.record_count = static_cast< std::uint32_t >( encoded_parents.size() + encoded_siblings.size() );
	header.tag_capacity = usage.capacity();

	std::ofstream file { path, std::ios::binary | std::ios::trunc };
	if ( !file ) throw std::runtime_error( std::format( "Failed to open {} for writing", path.string() ) );

	file.write( reinterpret_cast< const char* >( &header ), sizeof( header ) );
	file.write(
		reinterpret_cast< const char* >( compressed.data() ), static_cast< std::streamsize >( compressed.size() ) );
	file.close();
	if ( !file ) throw std::runtime_error( std::format( "Failed to write {}", path.string() ) );

	return stats;
}

} // namespace idhan::hydrus::ptr
