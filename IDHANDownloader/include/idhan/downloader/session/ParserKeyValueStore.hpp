#pragma once

#include <chrono>
#include <expected>
#include <memory>
#include <optional>
#include <string>

#include "idhan/downloader/bindings/reflect/Method.hpp"
#include "idhan/downloader/handles/JSObject.hpp"

namespace idhan::downloader
{

class ParserHost;

struct KeyValueEntry
{
	std::string json;
	std::optional< std::chrono::seconds > lifetime;
};

std::expected< KeyValueEntry, js::JSException > makeKeyValueEntry(
	const js::JSObject& receiver,
	const js::JSValueHandle& value,
	const std::optional< js::JSValueHandle >& lifetime,
	const char* invalid_json );

class ParserKeyValueStore
{
	std::shared_ptr< ParserHost > m_host;
	std::string m_parser;

  public:

	ParserKeyValueStore( std::shared_ptr< ParserHost > host, std::string parser );

	[[= js::Method( "get" )]] std::expected< js::JSValueHandle, js::JSException > get(
		const js::JSObject& receiver,
		std::string key ) const;

	[[= js::Method( "set" )]] std::expected< void, js::JSException > set(
		const js::JSObject& receiver,
		std::string key,
		js::JSValueHandle value,
		std::optional< js::JSValueHandle > lifetime ) const;

	[[= js::Method( "delete" )]] bool erase( std::string key ) const;
};

} // namespace idhan::downloader
