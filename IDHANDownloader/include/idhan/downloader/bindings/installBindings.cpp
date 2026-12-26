
#include "installBindings.hpp"

#include <spdlog/spdlog.h>

#include "crypto/Crypto.hpp"
#include "fetch/fetch.hpp"
#include "idhan/downloader/session/installSessionBindings.hpp"
#include "file/Blob.hpp"
#include "idhan/downloader/IDHANJSRuntime.hpp"
#include "misc/Headers.hpp"
#include "reflect/install.hpp"
#include "url/URL.hpp"
#include "url/URLPatternBindings.hpp"
#include "url/URLSearchParamsBindings.hpp"

namespace idhan::js
{

std::expected< std::shared_ptr< IDHANJSRuntime >, JSException > installBindings(
	std::shared_ptr< IDHANJSRuntime > ctx,
	UrlStateLookup lookup )
{
	auto buffer_source_e { ctx->bufferSourceIntrinsics().initialize( ctx->sharedContext() ) };
	if ( !buffer_source_e.has_value() ) return std::unexpected { std::move( buffer_source_e.error() ) };

	auto headers_e { installClassBindings< Headers >( ctx ) };

	if ( !headers_e.has_value() ) return std::unexpected { std::move( headers_e.error() ) };

	// ada bindings
	auto url_e { installClassBindings< URL >( ctx ) };

	if ( !url_e.has_value() ) return std::unexpected { std::move( url_e.error() ) };
	auto params_e { installURLSearchParamsBindings( ctx ) };

	if ( !params_e.has_value() ) return std::unexpected { std::move( params_e.error() ) };
	auto pattern_e { installURLPatternBindings( ctx ) };

	if ( !pattern_e.has_value() ) return std::unexpected { std::move( pattern_e.error() ) };

	auto fetch_e { fetch::installBindings( ctx ) };

	if ( !fetch_e.has_value() ) return std::unexpected { std::move( fetch_e.error() ) };

	auto blob_e { installClassBindings< Blob >( ctx ) };

	if ( !blob_e.has_value() ) return std::unexpected { std::move( blob_e.error() ) };

	auto crypto_e { crypto::installCrypto( ctx ) };

	if ( !crypto_e.has_value() ) return std::unexpected { std::move( crypto_e.error() ) };

	auto session_e { downloader::installSessionBindings( ctx ) };

	if ( !session_e.has_value() ) return std::unexpected { std::move( session_e.error() ) };

	auto api_e { installIDHANApi( ctx, std::move( lookup ) ) };

	if ( !api_e.has_value() ) return std::unexpected { std::move( api_e.error() ) };

	return ctx;
}

} // namespace idhan::js
