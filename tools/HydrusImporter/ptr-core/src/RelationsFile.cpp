#include "ptr/flatten/RelationsFile.hpp"

#include <algorithm>
#include <cstring>
#include <format>
#include <fstream>
#include <stdexcept>
#include <string>
#include <unordered_map>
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

std::vector< CollapsedRelation > collapseRelations( std::vector< RelationEvent > events )
{
	std::ranges::sort( events, relationLess );

	std::vector< CollapsedRelation > out;

	std::size_t start { 0 };
	while ( start < events.size() )
	{
		std::size_t end { start };
		while ( end < events.size() && events[ end ].a == events[ start ].a && events[ end ].b == events[ start ].b )
			++end;

		// The final event wins, including a delete at the same update index.
		const auto& last = events[ end - 1 ];
		out.push_back( { last.a, last.b, static_cast< EventOp >( last.op ) } );

		start = end;
	}

	return out;
}

RelationsFileStats writeRelationsFile(
	const std::filesystem::path& path,
	const std::vector< CollapsedRelation >& parents,
	const std::vector< CollapsedRelation >& siblings,
	const TagLookup& lookup,
	TagUsageSet* const usage )
{
	RelationsFileStats stats {};

	std::vector< std::uint32_t > distinct;
	for ( const auto* const list : { &parents, &siblings } )
	{
		for ( const auto& relation : *list )
		{
			distinct.push_back( relation.a );
			distinct.push_back( relation.b );
		}
	}
	std::ranges::sort( distinct );
	distinct.erase( std::ranges::unique( distinct ).begin(), distinct.end() );

	std::vector< ChunkStringEntry > strings;
	std::unordered_map< std::uint32_t, std::uint32_t > id_to_index;
	strings.reserve( distinct.size() );
	id_to_index.reserve( distinct.size() );

	for ( const auto tag_id : distinct )
	{
		const auto text = lookup( tag_id );
		if ( !text.has_value() ) continue;

		id_to_index.emplace( tag_id, static_cast< std::uint32_t >( strings.size() ) );
		strings.push_back( ChunkStringEntry { tag_id, std::string( *text ) } );

		if ( usage != nullptr ) usage->mark( tag_id );
	}

	const auto encode = [ & ]( const std::vector< CollapsedRelation >& list, std::uint64_t& counter )
	{
		std::vector< RelationRecord > out;
		out.reserve( list.size() );
		for ( const auto& relation : list )
		{
			const auto a = id_to_index.find( relation.a );
			const auto b = id_to_index.find( relation.b );
			if ( a == id_to_index.end() || b == id_to_index.end() )
			{
				++stats.missing_definitions;
				continue;
			}
			out.push_back( RelationRecord { a->second, b->second, relation.op } );
			++counter;
		}
		return out;
	};

	const auto encoded_parents = encode( parents, stats.parents );
	const auto encoded_siblings = encode( siblings, stats.siblings );

	std::vector< std::byte > body;

	for ( const auto& entry : strings )
	{
		appendPod( body, entry.ptr_tag_id );
		appendPod( body, static_cast< std::uint32_t >( entry.tag.size() ) );
		const auto* const bytes = reinterpret_cast< const std::byte* >( entry.tag.data() );
		body.insert( body.end(), bytes, bytes + entry.tag.size() );
	}

	appendPod( body, static_cast< std::uint32_t >( encoded_parents.size() ) );
	appendPod( body, static_cast< std::uint32_t >( encoded_siblings.size() ) );

	for ( const auto* const list : { &encoded_parents, &encoded_siblings } )
	{
		for ( const auto& record : *list )
		{
			appendPod( body, record.a_index );
			appendPod( body, record.b_index );
			appendPod( body, static_cast< std::uint8_t >( record.op ) );
		}
	}

	const auto compressed = compressPayload( body );

	ChunkHeader header {};
	header.magic = RELATIONS_MAGIC;
	header.version = CHUNK_FORMAT_VERSION;
	header.body_size = body.size();
	header.record_count = static_cast< std::uint32_t >( encoded_parents.size() + encoded_siblings.size() );
	header.string_count = static_cast< std::uint32_t >( strings.size() );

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
