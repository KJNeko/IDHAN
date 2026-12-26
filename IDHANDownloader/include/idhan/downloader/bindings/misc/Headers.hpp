#pragma once

#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "../reflect/Method.hpp"
#include "idhan/downloader/handles/JSFunc.hpp"

namespace idhan::js
{

class IDHANJSRuntime;
struct HeadersIterator;

using HeaderFields = std::vector< std::pair< std::string, std::string > >;

// Values are stored as raw bytes, which JavaScript sees as Latin-1.
class Headers : public std::enable_shared_from_this< Headers >
{
	HeaderFields m_fields {};

  public:

	std::expected< void, JSException > fill( const JSValueHandle& init );
	void appendField( std::string name, std::string value );
	[[nodiscard]] std::optional< std::string > combined( std::string_view name ) const;
	[[nodiscard]] HeaderFields sorted() const;
	[[nodiscard]] HeaderFields requestFields() const;

	[[= js::Method( "append" )]] std::expected< void, JSException > append(
		const JSObject& receiver,
		std::string name,
		const std::string& value );
	[[= js::Method( "delete" )]] std::expected< void, JSException > remove(
		const JSObject& receiver,
		const std::string& name );
	[[= js::Method( "get" )]] std::expected< std::optional< std::string >, JSException > get(
		const JSObject& receiver,
		const std::string& name ) const;
	[[= js::Method( "getSetCookie" )]] std::vector< std::string > getSetCookie() const;
	[[= js::Method( "has" )]] std::expected< bool, JSException > has(
		const JSObject& receiver,
		const std::string& name ) const;
	[[= js::Method( "set" )]] std::expected< void, JSException > set(
		const JSObject& receiver,
		std::string name,
		const std::string& value );
	[[= js::Method( "forEach" )]] std::expected< void, JSException > forEach(
		const JSObject& receiver,
		JSFunc callback,
		std::optional< JSValueHandle > this_arg ) const;

	[[= js::Method( "keys" )]] std::shared_ptr< HeadersIterator > keys() const;
	[[= js::Method( "values" )]] std::shared_ptr< HeadersIterator > values() const;
	[[= js::Method( "entries", WellKnownSymbol::iterator )]] std::shared_ptr< HeadersIterator > entries() const;

	static std::expected< void, JSException > install( const std::shared_ptr< IDHANJSRuntime >& runtime );
};

} // namespace idhan::js
