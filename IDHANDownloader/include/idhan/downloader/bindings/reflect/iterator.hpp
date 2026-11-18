#pragma once

#include "base.hpp"

namespace idhan::js
{

template < typename T >
void installIteratorBindings(
	const std::shared_ptr< IDHANJSRuntime >& runtime,
	JSAtom iterator_atom,
	JSAtom tag_atom,
	const char* name )
{
	const auto class_id { registerBindingClass< T >( runtime, name ) };
	auto proto { runtime->createIteratorPrototype( iterator_atom ) };
	installPrototypeBindings< T >( runtime, proto );
	runtime->defineTag( proto, tag_atom, name );
	runtime->setClassProto( class_id, proto );
}

} // namespace idhan::js
