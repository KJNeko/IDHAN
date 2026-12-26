#include "SubscriptionKeyValueStore.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <utility>

#include "ParserHost.hpp"
#include "idhan/downloader/bindings/conversions/convertFromJS.hpp"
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

static constexpr std::int64_t longest_lifetime_seconds { 3155760000LL };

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
	const auto& context { receiver.context() };
	auto json_e { value.stringifyJson() };
	if ( !json_e.has_value() ) return std::unexpected { std::move( json_e.error() ) };

	if ( json_e->isUndefined() )
		return std::unexpected { js::JSException::typeError( context, "Subscription key-value entries must be JSON" ) };

	auto text_e { json_e->toString() };
	if ( !text_e.has_value() ) return std::unexpected { std::move( text_e.error() ) };

	std::optional< std::chrono::seconds > duration;
	if ( lifetime && !lifetime->isUndefined() )
	{
		auto seconds_e { js::convertFromJS< std::int64_t >( context.get(), lifetime->get() ) };
		if ( !seconds_e.has_value() ) return std::unexpected { std::move( seconds_e.error() ) };

		duration = std::chrono::seconds { std::clamp< std::int64_t >( *seconds_e, 0, longest_lifetime_seconds ) };
	}

	auto stored { m_host->storeSubscriptionValue( std::move( key ), std::move( *text_e ), duration ) };
	return js::startPromise( context, std::move( stored ), m_host );
}

js::JSValueHandle SubscriptionKeyValueStore::erase( const js::JSObject& receiver, std::string key ) const
{
	return js::startPromise( receiver.context(), m_host->eraseSubscriptionValue( std::move( key ) ), m_host );
}

} // namespace idhan::downloader
