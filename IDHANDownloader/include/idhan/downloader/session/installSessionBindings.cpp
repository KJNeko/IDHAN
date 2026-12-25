#include "installSessionBindings.hpp"

#include "ParserKeyValueStore.hpp"
#include "ParserSession.hpp"
#include "ParserSite.hpp"
#include "QueuedImport.hpp"
#include "SubscriptionKeyValueStore.hpp"
#include "idhan/downloader/IDHANJSRuntime.hpp"
#include "idhan/downloader/bindings/file/ImportableFile.hpp"
#include "idhan/downloader/bindings/reflect/install.hpp"

namespace idhan::downloader
{

std::expected< void, js::JSException > installSessionBindings( const std::shared_ptr< js::IDHANJSRuntime >& runtime )
{
	auto store_e { js::installClassBindings< ParserKeyValueStore >( runtime ) };
	if ( !store_e.has_value() ) return std::unexpected { std::move( store_e.error() ) };

	auto subscription_store_e { js::installClassBindings< SubscriptionKeyValueStore >( runtime ) };
	if ( !subscription_store_e.has_value() ) return std::unexpected { std::move( subscription_store_e.error() ) };

	auto signal_e { js::installClassBindings< DeadSubscriptionSignal >( runtime ) };
	if ( !signal_e ) return std::unexpected { std::move( signal_e.error() ) };

	auto site_e { js::installClassBindings< ParserSite >( runtime ) };
	if ( !site_e.has_value() ) return std::unexpected { std::move( site_e.error() ) };

	auto import_e { js::installClassBindings< QueuedImport >( runtime ) };
	if ( !import_e.has_value() ) return std::unexpected { std::move( import_e.error() ) };

	return js::installClassBindings< ParserSession >( runtime );
}

} // namespace idhan::downloader
