#include "urlTypes.hpp"

#include <string>
#include <vector>

#include "idhan/db/DBContext.hpp"

namespace idhan::db
{

runtime::Task<> applyUrlTypes( DBContext& db, const std::span< const helpers::CanonicalUrl > urls )
{
	std::vector< std::string > typed_urls {};
	std::vector< std::string > types {};
	for ( const auto& [ url, type ] : urls )
	{
		if ( type == downloader::URLType::unknown ) continue;

		typed_urls.push_back( url );
		types.emplace_back( downloader::toString( type ) );
	}

	if ( typed_urls.empty() ) co_return;

	DBBindings bindings {};
	bindings.bind( std::move( typed_urls ) );
	bindings.bind( std::move( types ) );
	co_await db
		.query(
			//language=postgresql
			R"SQL(
				UPDATE
				    urls
				SET url_type = typed.url_type::UrlType
				FROM UNNEST($1::text[], $2::text[]) AS typed (url, url_type)
				WHERE urls.url = typed.url
				    AND urls.url_type <> typed.url_type::UrlType
			)SQL",
			std::move( bindings ) )
		.result();
}

} // namespace idhan::db
