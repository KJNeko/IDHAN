#pragma once

#include <expected>
#include <memory>
#include <optional>
#include <string_view>
#include <utility>

#include "idhan/downloader/handles/JSArray.hpp"

namespace idhan::js
{

enum class IteratorKind
{
	Keys,
	Values,
	Entries
};

inline std::expected< std::optional< JSValueHandle >, JSException > pairIteratorValue(
	const std::shared_ptr< JSContext >& context,
	const IteratorKind kind,
	const std::string_view first,
	const std::string_view second )
{
	if ( kind != IteratorKind::Entries )
	{
		auto item_e { JSValueHandle::fromString( context, kind == IteratorKind::Keys ? first : second ) };

		if ( !item_e.has_value() ) return std::unexpected { std::move( item_e.error() ) };

		auto& item { *item_e };
		return std::optional< JSValueHandle > { std::move( item ) };
	}

	auto name_e { JSValueHandle::fromString( context, first ) };

	if ( !name_e.has_value() ) return std::unexpected { std::move( name_e.error() ) };

	auto text_e { JSValueHandle::fromString( context, second ) };

	if ( !text_e.has_value() ) return std::unexpected { std::move( text_e.error() ) };

	auto entry_e { JSArray::create( context ) };

	if ( !entry_e.has_value() ) return std::unexpected { std::move( entry_e.error() ) };

	auto& entry { *entry_e };
	const auto& name { *name_e };
	auto name_status_e { entry.setElement( 0, name ) };

	if ( !name_status_e.has_value() ) return std::unexpected { std::move( name_status_e.error() ) };

	const auto& text { *text_e };
	auto text_status_e { entry.setElement( 1, text ) };

	if ( !text_status_e.has_value() ) return std::unexpected { std::move( text_status_e.error() ) };

	return std::optional< JSValueHandle > { std::move( entry ) };
}

} // namespace idhan::js
