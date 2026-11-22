
#include "installBindings.hpp"

#include <spdlog/spdlog.h>

#include "fetch/fetch.hpp"
#include "file/Blob.hpp"
#include "file/ImportableFile.hpp"
#include "idhan/downloader/IDHANJSRuntime.hpp"
#include "misc/Headers.hpp"
#include "reflect/install.hpp"
#include "url/URL.hpp"
#include "url/URLSearchParamsBindings.hpp"

namespace idhan::js
{

std::expected< std::shared_ptr< IDHANJSRuntime >, JSException > installBindings( std::shared_ptr< IDHANJSRuntime > ctx )
{
	auto headers_e { installClassBindings< Headers >( ctx ) };

	if ( !headers_e.has_value() ) return std::unexpected { std::move( headers_e.error() ) };

	// ada bindings
	auto url_e { installClassBindings< URL >( ctx ) };

	if ( !url_e.has_value() ) return std::unexpected { std::move( url_e.error() ) };
	auto params_e { installURLSearchParamsBindings( ctx ) };

	if ( !params_e.has_value() ) return std::unexpected { std::move( params_e.error() ) };
	auto fetch_e { fetch::installBindings( ctx ) };

	if ( !fetch_e.has_value() ) return std::unexpected { std::move( fetch_e.error() ) };

	auto blob_e { installClassBindings< Blob >( ctx ) };

	if ( !blob_e.has_value() ) return std::unexpected { std::move( blob_e.error() ) };

	auto importable_e { ImportableFile::install( ctx ) };

	if ( !importable_e.has_value() ) return std::unexpected { std::move( importable_e.error() ) };

	return ctx;
}

} // namespace idhan::js
