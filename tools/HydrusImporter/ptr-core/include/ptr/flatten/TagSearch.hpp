#pragma once

#include <functional>
#include <string>
#include <vector>

#include "ptr/flatten/DefinitionStore.hpp"

namespace idhan::hydrus::ptr
{

//! Return false to cancel. Equal counts indicate dictionary resolution.
using SearchProgress = std::function< bool( std::size_t completed_chunks, std::size_t total_chunks ) >;

//! Direct, active mappings only. An empty list means no active tags, nullopt means cancellation.
std::optional< std::vector< std::string > > findCompactTags(
	const std::filesystem::path& directory,
	const std::array< std::byte, SHA256_BYTES >& sha256,
	const SearchProgress& progress = {} );

} // namespace idhan::hydrus::ptr
