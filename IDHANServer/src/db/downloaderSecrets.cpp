#include "downloaderSecrets.hpp"

#include <memory>
#include <stdexcept>
#include <string_view>
#include <utility>

#include "idhan/db/DBContext.hpp"
#include "idhan/downloader/URLHostname.hpp"

namespace idhan::db
{

runtime::Task< Json::Value > findDownloaderSecrets( DBContext& db, std::string hostname, const bool exact )
{
	auto suffix { downloader::normalizeHostname( hostname ) };
	std::vector< std::string > candidates { std::string { suffix } };
	while ( !exact && !suffix.starts_with( '[' ) )
	{
		const auto dot { suffix.find( '.' ) };
		if ( dot == std::string_view::npos ) break;

		suffix.remove_prefix( dot + 1 );
		candidates.emplace_back( suffix );
	}

	DBBindings bindings;
	bindings.bind( candidates );
	const auto rows {
		co_await db
			.query(
				R"SQL(
		SELECT secrets::text
		FROM downloader_secrets
		WHERE hostname = ANY($1)
		ORDER BY length(hostname) DESC
		LIMIT 1
	)SQL",
				std::move( bindings ) )
			.rows< std::string >()
	};
	if ( rows.empty() ) co_return Json::Value { exact ? Json::nullValue : Json::objectValue };

	const auto [ text ] { rows.row( 0 ) };
	const std::unique_ptr< Json::CharReader > reader { Json::CharReaderBuilder {}.newCharReader() };
	Json::Value secrets;
	if ( !reader->parse( text.data(), text.data() + text.size(), &secrets, nullptr ) )
		throw std::runtime_error { "Invalid stored downloader secrets" };

	co_return secrets;
}

runtime::Task< std::vector< std::string > > listDownloaderSecretHosts( DBContext& db )
{
	const auto rows {
		co_await db.query( "SELECT hostname FROM downloader_secrets ORDER BY hostname" ).rows< std::string >()
	};
	std::vector< std::string > hostnames;
	hostnames.reserve( rows.size() );
	for ( const auto& [ hostname ] : rows ) hostnames.push_back( hostname );

	co_return hostnames;
}

runtime::Task<> updateDownloaderSecrets( DBContext& db, Json::Value updates )
{
	DBBindings bindings;
	bindings.bind( secret( Json::writeString( Json::StreamWriterBuilder {}, updates ) ) );
	co_await db
		.query(
			R"SQL(
		WITH updates AS (
			SELECT key AS hostname, value AS secrets
			FROM jsonb_each($1::jsonb)
		), removed AS (
			DELETE FROM downloader_secrets USING updates
			WHERE downloader_secrets.hostname = updates.hostname AND updates.secrets = 'null'::jsonb
		)
		INSERT INTO downloader_secrets (hostname, secrets)
		SELECT hostname, secrets FROM updates WHERE secrets <> 'null'::jsonb
		ORDER BY hostname
		ON CONFLICT (hostname) DO UPDATE SET secrets = EXCLUDED.secrets
	)SQL",
			std::move( bindings ) )
		.result();
}

runtime::Task< bool > replaceDownloaderSecret(
	DBContext& db,
	std::string hostname,
	Json::Value expected,
	Json::Value replacement )
{
	DBBindings bindings;
	bindings.bind( std::move( hostname ) );
	if ( expected.isNull() )
	{
		bindings.bind( secret( Json::writeString( Json::StreamWriterBuilder {}, replacement ) ) );
		const auto inserted {
			co_await db
				.query(
					"INSERT INTO downloader_secrets (hostname, secrets) VALUES ($1, $2::jsonb) "
					"ON CONFLICT (hostname) DO NOTHING RETURNING hostname",
					std::move( bindings ) )
				.rows< std::string >()
		};
		co_return !inserted.empty();
	}

	bindings.bind( secret( Json::writeString( Json::StreamWriterBuilder {}, expected ) ) );
	bindings.bind( secret( Json::writeString( Json::StreamWriterBuilder {}, replacement ) ) );
	const auto rows {
		co_await db
			.query(
				"UPDATE downloader_secrets SET secrets = $3::jsonb "
				"WHERE hostname = $1 AND secrets = $2::jsonb RETURNING hostname",
				std::move( bindings ) )
			.rows< std::string >()
	};
	co_return !rows.empty();
}

} // namespace idhan::db
