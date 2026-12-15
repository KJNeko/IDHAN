#include "ParserKeyValueStore.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <utility>

#include "ParserHost.hpp"
#include "idhan/downloader/bindings/conversions/convertFromJS.hpp"

namespace idhan::downloader
{

static constexpr std::chrono::seconds default_lifetime { 86400 };
static constexpr std::int64_t longest_lifetime_seconds { 3155760000LL };

ParserKeyValueStore::ParserKeyValueStore( std::shared_ptr< ParserHost > host, std::string parser ) :
  m_host( std::move( host ) ),
  m_parser( std::move( parser ) )
{}

std::expected< js::JSValueHandle, js::JSException > ParserKeyValueStore::get(
	const js::JSObject& receiver,
	std::string key ) const
{
	const auto& context { receiver.context() };
	const auto stored { m_host->loadValue( m_parser, key ) };
	if ( !stored ) return js::JSValueHandle { context, JS_UNDEFINED };

	js::JSValueHandle value { context, JS_ParseJSON( context.get(), stored->c_str(), stored->size(), "<kv>" ) };
	if ( value.isException() ) return std::unexpected { js::JSException::take( context ) };

	return value;
}

std::expected< KeyValueEntry, js::JSException > makeKeyValueEntry(
	const js::JSObject& receiver,
	const js::JSValueHandle& value,
	const std::optional< js::JSValueHandle >& lifetime,
	const char* invalid_json )
{
	const auto& context { receiver.context() };
	auto json_e { value.stringifyJson() };
	if ( !json_e.has_value() ) return std::unexpected { std::move( json_e.error() ) };

	if ( json_e->isUndefined() ) return std::unexpected { js::JSException::typeError( context, invalid_json ) };

	auto text_e { json_e->toString() };
	if ( !text_e.has_value() ) return std::unexpected { std::move( text_e.error() ) };

	std::optional< std::chrono::seconds > duration;
	if ( lifetime && !lifetime->isUndefined() )
	{
		auto seconds_e { js::convertFromJS< std::int64_t >( context.get(), lifetime->get() ) };
		if ( !seconds_e.has_value() ) return std::unexpected { std::move( seconds_e.error() ) };

		duration = std::chrono::seconds { std::clamp< std::int64_t >( *seconds_e, 0, longest_lifetime_seconds ) };
	}

	return KeyValueEntry { std::move( *text_e ), duration };
}

std::expected< void, js::JSException > ParserKeyValueStore::set(
	const js::JSObject& receiver,
	std::string key,
	js::JSValueHandle value,
	std::optional< js::JSValueHandle > lifetime ) const
{
	auto entry { makeKeyValueEntry( receiver, value, lifetime, "Parser key-value entries must be JSON" ) };
	if ( !entry ) return std::unexpected { std::move( entry.error() ) };

	m_host->storeValue( m_parser, key, std::move( entry->json ), entry->lifetime.value_or( default_lifetime ) );
	return {};
}

bool ParserKeyValueStore::erase( std::string key ) const
{
	return m_host->eraseValue( m_parser, key );
}

} // namespace idhan::downloader
