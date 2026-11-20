#pragma once

#include <utility>

#include "quickjs.h"

namespace idhan::js
{

class ScopedJSAtom
{
	JSContext* m_context;
	JSAtom m_atom;

  public:

	ScopedJSAtom( JSContext* context, JSAtom atom ) : m_context( context ), m_atom( atom ) {}

	ScopedJSAtom( const ScopedJSAtom& ) = delete;
	ScopedJSAtom& operator=( const ScopedJSAtom& ) = delete;

	~ScopedJSAtom() { JS_FreeAtom( m_context, m_atom ); }

	[[nodiscard]] JSAtom get() const { return m_atom; }

	JSAtom release() { return std::exchange( m_atom, JS_ATOM_NULL ); }
};

} // namespace idhan::js
