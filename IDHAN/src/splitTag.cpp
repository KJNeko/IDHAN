#include "splitTag.hpp"

namespace idhan
{

std::pair< std::string, std::string > splitTag( const std::string_view str )
{
	const auto separator { str.find( TAG_NAMESPACE_DELIMTER ) };
	if ( separator == std::string_view::npos ) return { {}, std::string { str } };

	return { std::string { str.substr( 0, separator ) }, std::string { str.substr( separator + 1 ) } };
}

} // namespace idhan
