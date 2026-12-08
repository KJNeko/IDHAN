#pragma once

#include <map>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "idhan/http/routing/ReflectedRoutes.hpp"
#include "idhan/http/routing/RouteSpec.hpp"

namespace idhan::db
{
class DBContext;
}

namespace idhan::httpapi
{

using DownloaderSecretValue = std::optional< std::variant< std::string, double, bool > >;
using DownloaderSecretObject = std::map< std::string, DownloaderSecretValue >;
using DownloaderSecretUpdates = std::map< std::string, std::optional< DownloaderSecretObject > >;

//! Normalizes a bare hostname from a request, or rejects anything with a scheme, port, path or credentials.
[[nodiscard]] std::optional< std::string > downloaderHostname( const std::string& input );

struct DownloaderSecretHosts
{
	std::vector< std::string > hostnames;
};

struct DownloaderSecretsUpdated
{
	bool updated;
};

[[= http::Endpoint { proxygen::HTTPMethod::GET, "/downloader/secrets" }]]
	[ [= http::Group { "Downloader" }] ] http::HTTPTask< http::JsonResult< DownloaderSecretHosts > >
		listDownloaderSecrets( db::DBContext& db );

[[= http::Endpoint { proxygen::HTTPMethod::POST, "/downloader/secrets" }]]
	[ [= http::Group { "Downloader" }] ][ [= http::Output< http::ErrorResponse > { 400 }] ]
	[ [= http::Input< DownloaderSecretUpdates > {}] ] http::HTTPTask< http::JsonResult< DownloaderSecretsUpdated > >
		setDownloaderSecrets( db::DBContext& db, http::RequestContext context );

} // namespace idhan::httpapi
