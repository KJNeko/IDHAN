#include "SubscriptionKeyValueStore.hpp"

#include <utility>

#include "ParserHost.hpp"
#include "ParserKeyValueStore.hpp"
#include "idhan/downloader/bindings/promise/startPromise.hpp"

namespace idhan::js
{

JSValue convertFromNative( JSContext* ctx, StoredJson&& value )
{
	if ( !value.text ) return JS_UNDEFINED;

	return JS_ParseJSON( ctx, value.text->c_str(), value.text->size(), "<subscriptionKv>" );
}

} // namespace idhan::js

namespace idhan::downloader
{

static folly::coro::Task< js::StoredJson > loadStoredJson( std::shared_ptr< ParserHost > host, std::string key )
{
	co_return js::StoredJson { co_await host->loadSubscriptionValue( std::move( key ) ) };
}

SubscriptionKeyValueStore::SubscriptionKeyValueStore( std::shared_ptr< ParserHost > host ) : m_host( std::move( host ) )
{}

js::JSValueHandle SubscriptionKeyValueStore::get( const js::JSObject& receiver, std::string key ) const
{
	return js::startPromise( receiver.context(), loadStoredJson( m_host, std::move( key ) ), m_host );
}

std::expected< js::JSValueHandle, js::JSException > SubscriptionKeyValueStore::set(
	const js::JSObject& receiver,
	std::string key,
	js::JSValueHandle value,
	std::optional< js::JSValueHandle > lifetime ) const
{
	auto entry { makeKeyValueEntry( receiver, value, lifetime, "Subscription key-value entries must be JSON" ) };
	if ( !entry ) return std::unexpected { std::move( entry.error() ) };

	auto stored { m_host->storeSubscriptionValue( std::move( key ), std::move( entry->json ), entry->lifetime ) };
	return js::startPromise( receiver.context(), std::move( stored ), m_host );
}

js::JSValueHandle SubscriptionKeyValueStore::erase( const js::JSObject& receiver, std::string key ) const
{
	return js::startPromise( receiver.context(), m_host->eraseSubscriptionValue( std::move( key ) ), m_host );
}

} // namespace idhan::downloader
