#pragma once

#include <utility>

#include "JSException.hpp"

namespace idhan::js
{

class ScopedJSAtom
{
	std::shared_ptr< JSContext > m_context {};
	JSRuntime* m_runtime;
	JSAtom m_atom;

	ScopedJSAtom( JSRuntime* runtime, JSAtom atom ) : m_runtime( runtime ), m_atom( atom ) {}

  public:

	ScopedJSAtom( JSContext* context, JSAtom atom ) : m_runtime( JS_GetRuntime( context ) ), m_atom( atom ) {}

	ScopedJSAtom( const std::shared_ptr< JSContext >& context, JSAtom atom ) :
	  m_context( context ),
	  m_runtime( JS_GetRuntime( context.get() ) ),
	  m_atom( atom )
	{}

	ScopedJSAtom( const ScopedJSAtom& ) = delete;
	ScopedJSAtom& operator=( const ScopedJSAtom& ) = delete;

	ScopedJSAtom( ScopedJSAtom&& other ) noexcept :
	  m_context( std::move( other.m_context ) ),
	  m_runtime( other.m_runtime ),
	  m_atom( other.release() )
	{}

	ScopedJSAtom& operator=( ScopedJSAtom&& other ) noexcept
	{
		if ( this == &other ) return *this;

		JS_FreeAtomRT( m_runtime, m_atom );
		m_context = std::move( other.m_context );
		m_runtime = other.m_runtime;
		m_atom = other.release();
		return *this;
	}

	[[nodiscard]] static std::expected< ScopedJSAtom, JSException > fromValue( const JSValueHandle& value )
	{
		const auto& context { value.context() };

		if ( !context ) return std::unexpected { JSException { "JavaScript atom requires a context" } };

		const auto atom { JS_ValueToAtom( context.get(), value.get() ) };

		if ( atom == JS_ATOM_NULL ) return std::unexpected { JSException::take( context ) };

		return ScopedJSAtom { context, atom };
	}

	[[nodiscard]] ScopedJSAtom duplicateForRuntime( JSContext* context ) const
	{
		return ScopedJSAtom { m_runtime, JS_DupAtom( context, m_atom ) };
	}

	[[nodiscard]] std::expected< JSValueHandle, JSException > toValue() const
	{
		if ( !m_context ) return std::unexpected { JSException { "JavaScript atom has no context" } };

		JSValueHandle value { m_context, JS_AtomToValue( m_context.get(), m_atom ) };

		if ( value.isException() ) return std::unexpected { JSException::take( m_context ) };

		return value;
	}

	~ScopedJSAtom() { JS_FreeAtomRT( m_runtime, m_atom ); }

	[[nodiscard]] JSAtom get() const { return m_atom; }

	JSAtom release() { return std::exchange( m_atom, JS_ATOM_NULL ); }
};

} // namespace idhan::js
