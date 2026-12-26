#pragma once

#include <cstdint>
#include <filesystem>
#include <vector>

#include "ptr/flatten/ChunkFormat.hpp"
#include "ptr/flatten/FlattenScan.hpp"

namespace idhan::hydrus::ptr
{

inline constexpr const char* RELATIONS_FILENAME { "relations.idhanptr" };

struct CollapsedRelation
{
	std::uint32_t a;
	std::uint32_t b;
	EventOp op;
};

std::vector< CollapsedRelation > collapseRelations( std::vector< RelationEvent > events );

struct RelationsFileStats
{
	std::uint64_t parents { 0 };
	std::uint64_t siblings { 0 };
	std::uint64_t missing_definitions { 0 };
};

struct RelationRecord
{
	std::uint32_t a_index { 0 };
	std::uint32_t b_index { 0 };
	EventOp op { EventOp::Add };
};

struct RelationsFile
{
	std::vector< ChunkStringEntry > strings {};
	std::vector< RelationRecord > parents {};
	std::vector< RelationRecord > siblings {};
};

RelationsFileStats writeRelationsFile( const std::filesystem::path& path,
                                       const std::vector< CollapsedRelation >& parents,
                                       const std::vector< CollapsedRelation >& siblings,
	const TagLookup& lookup,
	TagUsageSet* usage = nullptr );

} // namespace idhan::hydrus::ptr
