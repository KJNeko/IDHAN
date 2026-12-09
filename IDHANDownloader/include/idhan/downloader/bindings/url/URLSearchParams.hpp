#pragma once

#include <ada.h>
#include <cstddef>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "../reflect/GetSet.hpp"
#include "../reflect/Method.hpp"
#include "URLState.hpp"
#include "idhan/downloader/handles/JSFunc.hpp"

namespace idhan::js
{
struct SearchParamsIterator;
}

class URLSearchParams : public std::enable_shared_from_this< URLSearchParams >
{
	std::shared_ptr< idhan::js::URLState > m_url {};
	ada::url_search_params m_detached {};

	void updateURL();

  public:

	URLSearchParams() = default;

	static std::unique_ptr< URLSearchParams > linked( std::shared_ptr< idhan::js::URLState > state );
	ada::url_search_params& list();
	[[nodiscard]] const ada::url_search_params& list() const;

	// sizeJS must be used for the binding since std::uint64_t binds to bigint
	uint64_t size() const;
	[[= idhan::js::Getter( "size" )]] double sizeJS() const;

	[[= idhan::js::Method( "append" )]] void append( const std::string& name, const std::string& value );
	[[= idhan::js::Method( "delete" )]] void remove(
		const std::string& name,
		const std::optional< std::string >& value );
	[[= idhan::js::Method( "get" )]] std::optional< std::string > get( const std::string& name );
	[[= idhan::js::Method( "getAll" )]] std::vector< std::string > getAll( const std::string& name );
	[[= idhan::js::Method( "has" )]] bool has( const std::string& name, const std::optional< std::string >& value );
	[[= idhan::js::Method( "set" )]] void set( const std::string& name, const std::string& value );
	[[= idhan::js::Method( "sort" )]] void sort();

	[[= idhan::js::Method( "toString" )]] std::string toString() const { return list().to_string(); }

	[[= idhan::js::Method( "forEach" )]] std::expected< void, idhan::js::JSException > forEach(
		const idhan::js::JSObject& receiver,
		idhan::js::JSFunc callback,
		std::optional< idhan::js::JSValueHandle > this_arg ) const;

	[[= idhan::js::Method( "keys" )]] std::shared_ptr< idhan::js::SearchParamsIterator > keys() const;
	[[= idhan::js::Method( "values" )]] std::shared_ptr< idhan::js::SearchParamsIterator > values() const;
	[[= idhan::js::Method( "entries", idhan::js::WellKnownSymbol::iterator )]] std::shared_ptr<
		idhan::js::SearchParamsIterator >
		entries() const;
};
