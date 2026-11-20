#pragma once

#include "base.hpp"
#include "idhan/downloader/handles/JSArray.hpp"
#include "idhan/downloader/handles/JSMethod.hpp"

namespace idhan::js
{

template < typename T >
std::expected< void, JSException > installIteratorBindings(
	const std::shared_ptr< IDHANJSRuntime >& runtime,
	JSAtom iterator_atom,
	JSAtom tag_atom,
	const char* name )
{
	auto class_id_e { registerBindingClass< T >( runtime, name ) };

	if ( !class_id_e.has_value() ) return std::unexpected { std::move( class_id_e.error() ) };

	const auto& class_id { *class_id_e };
	auto array_e { JSArray::create( runtime->sharedContext() ) };

	if ( !array_e.has_value() ) return std::unexpected { std::move( array_e.error() ) };

	auto& array { *array_e };
	auto iterator_method_e { array.getMethod( iterator_atom ) };

	if ( !iterator_method_e.has_value() ) return std::unexpected { std::move( iterator_method_e.error() ) };

	auto& iterator_method { *iterator_method_e };
	auto iterator_e { iterator_method.call().and_then( JSObject::fromValue ) };

	if ( !iterator_e.has_value() ) return std::unexpected { std::move( iterator_e.error() ) };

	auto& iterator { *iterator_e };
	auto array_iterator_prototype_e { iterator.getPrototype().and_then( JSObject::fromValue ) };

	if ( !array_iterator_prototype_e.has_value() )
		return std::unexpected { std::move( array_iterator_prototype_e.error() ) };

	auto& array_iterator_prototype { *array_iterator_prototype_e };
	auto iterator_prototype_e { array_iterator_prototype.getPrototype() };

	if ( !iterator_prototype_e.has_value() ) return std::unexpected { std::move( iterator_prototype_e.error() ) };

	auto& iterator_prototype { *iterator_prototype_e };
	auto proto_e { JSObject::createWithPrototype( iterator_prototype ) };

	if ( !proto_e.has_value() ) return std::unexpected { std::move( proto_e.error() ) };

	auto& proto { *proto_e };
	auto bindings_e { installPrototypeBindings< T >( proto ) };

	if ( !bindings_e.has_value() ) return std::unexpected { std::move( bindings_e.error() ) };
	auto tag_result_e { proto.defineTag( tag_atom, name ) };

	if ( !tag_result_e.has_value() ) return std::unexpected { std::move( tag_result_e.error() ) };
	auto class_proto_e { runtime->setClassProto( class_id, proto ) };

	if ( !class_proto_e.has_value() ) return std::unexpected { std::move( class_proto_e.error() ) };

	return {};
}

} // namespace idhan::js
