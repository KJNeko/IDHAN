#include "downloaderCookies.hpp"

#include <json/json.h>

#include <utility>

#include "idhan/db/DBContext.hpp"
#include "idhan/downloader/URLHostname.hpp"

namespace idhan::db
{

runtime::Task<> updateDownloaderCookies( DBContext& db, std::vector< downloader::BrowserCookieUpdate > updates )
{
	Json::Value entries { Json::arrayValue };
	for ( auto& update : updates )
	{
		Json::Value entry { Json::objectValue };
		entry[ "name" ] = std::move( update.name );
		entry[ "value" ] = update.value ? Json::Value { std::move( *update.value ) } : Json::Value {};
		entry[ "domain" ] = std::move( update.domain );
		entry[ "path" ] = std::move( update.path );
		entry[ "host_only" ] = update.host_only;
		if ( update.expires ) entry[ "expires" ] = static_cast< Json::Int64 >( *update.expires );

		entries.append( std::move( entry ) );
	}

	DBBindings bindings;
	bindings.bind( secret( Json::writeString( Json::StreamWriterBuilder {}, entries ) ) );
	co_await db
		.query(
			R"SQL(
				WITH updates AS (
				    SELECT DISTINCT ON (entry->>'domain', entry->>'path', entry->>'name')
				           entry->>'domain' AS domain, entry->>'path' AS path, entry->>'name' AS name,
				           entry->>'value' AS value, (entry->>'host_only')::boolean AS host_only,
				           COALESCE(to_timestamp((entry->>'expires')::double precision), 'infinity') AS expires
				    FROM jsonb_array_elements($1::jsonb) WITH ORDINALITY AS input(entry, position)
				    ORDER BY entry->>'domain', entry->>'path', entry->>'name', position DESC
				), removed AS (
				    DELETE FROM downloader_cookies AS cookie USING updates
				    WHERE (cookie.domain, cookie.path, cookie.name) = (updates.domain, updates.path, updates.name)
				      AND (updates.value IS NULL OR updates.expires <= now())
				)
				INSERT INTO downloader_cookies (domain, path, name, value, host_only, secure, expires)
				SELECT domain, path, name, value, host_only, TRUE, expires
				FROM updates WHERE value IS NOT NULL AND expires > now()
				ORDER BY domain, path, name
				ON CONFLICT (name, domain, path) DO UPDATE
				SET value = EXCLUDED.value, host_only = EXCLUDED.host_only,
				    secure = EXCLUDED.secure, expires = EXCLUDED.expires
			)SQL",
			std::move( bindings ) )
		.result();
}

runtime::Task< std::vector< downloader::BrowserCookie > > downloaderCookies( DBContext& db, std::string hostname )
{
	DBBindings bindings;
	bindings.bind( std::string { downloader::normalizeHostname( hostname ) } );
	const auto rows {
		co_await db
			.query(
				R"SQL(
					SELECT name, value, domain, path, host_only,
					       CASE WHEN isfinite(expires) THEN floor(extract(epoch FROM expires))::bigint END
					FROM downloader_cookies
					WHERE expires > now()
					  AND (domain = $1 OR (NOT host_only AND right($1, length(domain) + 1) = '.' || domain))
					ORDER BY length(path) DESC, host_only DESC, length(domain) DESC, name
				)SQL",
				std::move( bindings ) )
			.rows< std::string, std::string, std::string, std::string, bool, std::optional< std::int64_t > >()
	};
	std::vector< downloader::BrowserCookie > cookies;
	cookies.reserve( rows.size() );
	for ( const auto& [ name, value, domain, path, host_only, expires ] : rows )
		cookies.push_back( { name, value, domain, path, host_only, expires } );

	co_return cookies;
}

} // namespace idhan::db
