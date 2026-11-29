#pragma once

#include <expected>
#include <optional>
#include <utility>

#include "idhan/downloader/handles/JSObject.hpp"

namespace idhan::js
{

template < typename Cursor >
class JSIterator
{
	Cursor m_cursor;
	bool m_exhausted { false };

  public:

	explicit JSIterator( Cursor cursor ) : m_cursor( std::move( cursor ) ) {}

	std::expected< JSObject, JSException > next( const JSObject& receiver )
	{
		const auto& context { receiver.context() };
		std::optional< JSValueHandle > value;

		if ( !m_exhausted )
		{
			auto step_e { m_cursor.next( context ) };

			if ( !step_e.has_value() ) return std::unexpected { std::move( step_e.error() ) };

			auto& step { *step_e };
			value = std::move( step );
			m_exhausted = !value.has_value();
		}

		auto result_e { JSObject::create( context ) };

		if ( !result_e.has_value() ) return std::unexpected { std::move( result_e.error() ) };

		auto& result { *result_e };
		const JSValueHandle done { context, JS_NewBool( context.get(), m_exhausted ) };
		auto done_e { result.defineProperty( "done", done ) };

		if ( !done_e.has_value() ) return std::unexpected { std::move( done_e.error() ) };

		const JSValueHandle undefined { context, JS_UNDEFINED };
		auto value_e { result.defineProperty( "value", value ? *value : undefined ) };

		if ( !value_e.has_value() ) return std::unexpected { std::move( value_e.error() ) };

		return std::move( result );
	}
};

} // namespace idhan::js
