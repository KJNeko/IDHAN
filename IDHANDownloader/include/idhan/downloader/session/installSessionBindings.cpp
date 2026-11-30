#include "installSessionBindings.hpp"

#include "FollowAwaitable.hpp"
#include "ParserKeyValueStore.hpp"
#include "ParserSession.hpp"
#include "ParserSite.hpp"
#include "idhan/downloader/IDHANJSRuntime.hpp"
#include "idhan/downloader/bindings/file/ImportableFile.hpp"
#include "idhan/downloader/bindings/reflect/install.hpp"

namespace idhan::downloader
{

std::expected< void, js::JSException > installSessionBindings( const std::shared_ptr< js::IDHANJSRuntime >& runtime )
{
	auto store_e { js::installClassBindings< ParserKeyValueStore >( runtime ) };
	if ( !store_e.has_value() ) return std::unexpected { std::move( store_e.error() ) };

	auto site_e { js::installClassBindings< ParserSite >( runtime ) };
	if ( !site_e.has_value() ) return std::unexpected { std::move( site_e.error() ) };

	auto follow_e { js::installClassBindings< FollowAwaitable >( runtime ) };
	if ( !follow_e.has_value() ) return std::unexpected { std::move( follow_e.error() ) };

	return js::installClassBindings< ParserSession >( runtime );
}

} // namespace idhan::downloader
