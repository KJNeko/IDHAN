#pragma once

#include <ada.h>
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "../reflect/GetSet.hpp"
#include "../reflect/Method.hpp"
#include "URLState.hpp"

class URLSearchParams
{
	std::shared_ptr< idhan::js::URLState > m_url;
	ada::url_search_params m_detached;

	void updateURL();

  public:

	URLSearchParams() = default;

	static std::unique_ptr< URLSearchParams > linked( std::shared_ptr< idhan::js::URLState > state );
	ada::url_search_params& list();
	const ada::url_search_params& list() const;

	[[= idhan::js::Getter( "size" )]] std::size_t size() const { return list().size(); }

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
};
