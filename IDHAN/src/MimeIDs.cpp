#include "MimeIDs.hpp"

namespace idhan::mime_ids
{

std::optional< std::string_view > mimeName( const MimeID id )
{
	template for ( constexpr auto enumerator : std::define_static_array( std::meta::enumerators_of( ^^KnownMimeID ) ) )
	{
		if constexpr ( [:enumerator:] != INVALID )
		{
			constexpr auto annotations {
				std::define_static_array( std::meta::annotations_of_with_type( enumerator, ^^MimeMetadata ) )
			};
			static_assert( annotations.size() == 1, "Each MIME ID needs a name and extension" );
			constexpr auto metadata { std::meta::extract< MimeMetadata >( annotations[ 0 ] ) };
			if ( id == [:enumerator:] ) return std::string_view { metadata.name };
		}
	}

	return std::nullopt;
}

} // namespace idhan::mime_ids
