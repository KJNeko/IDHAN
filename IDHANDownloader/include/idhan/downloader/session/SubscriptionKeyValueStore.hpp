#pragma once

#include <expected>
#include <memory>
#include <optional>
#include <string>

#include "idhan/downloader/bindings/reflect/Method.hpp"
#include "idhan/downloader/handles/JSObject.hpp"
#include "quickjs.h"

namespace idhan::js
{

struct StoredJson
{
	std::optional< std::string > text;
};

//! Parses the stored JSON, or gives undefined for a missing entry.
JSValue convertFromNative( JSContext* ctx, StoredJson&& value );

} // namespace idhan::js

namespace idhan::downloader
{

class ParserHost;

//! JSON values kept in the database for one subscription, so they outlive the run that stored them.
class SubscriptionKeyValueStore
{
	std::shared_ptr< ParserHost > m_host;

  public:

	explicit SubscriptionKeyValueStore( std::shared_ptr< ParserHost > host );

	[[= js::Method( "get" )]] js::JSValueHandle get( const js::JSObject& receiver, std::string key ) const;

	[[= js::Method( "set" )]] std::expected< js::JSValueHandle, js::JSException > set(
		const js::JSObject& receiver,
		std::string key,
		js::JSValueHandle value,
		std::optional< js::JSValueHandle > lifetime ) const;

	[[= js::Method( "delete" )]] js::JSValueHandle erase( const js::JSObject& receiver, std::string key ) const;
};

} // namespace idhan::downloader
