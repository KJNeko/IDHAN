#pragma once

#include <expected>
#include <string>
#include <vector>

#include "idhan/downloader/handles/JSMethod.hpp"

namespace idhan::js
{

// Converts a Web IDL sequence< sequence< string > >.
std::expected< std::vector< std::vector< std::string > >, JSException > readStringSequences(
	const JSMethod& iterator_method,
	JSAtom iterator_atom );

} // namespace idhan::js
