#include "BufferSource.hpp"

#include <cstdint>
#include <span>
#include <utility>

#include "idhan/downloader/handles/JSMethod.hpp"
#include "idhan/downloader/handles/JSObject.hpp"

namespace idhan::js
{

static std::expected< std::uint64_t, JSException > indexProperty( const JSObject& object, const char* name )
{
	auto value_e { object.getProperty( name ) };
	if ( !value_e.has_value() ) return std::unexpected { std::move( value_e.error() ) };

	std::uint64_t index {};
	if ( JS_ToIndex( object.context().get(), &index, value_e->get() ) < 0 )
		return std::unexpected { JSException::take( object.context() ) };

	return index;
}

static std::expected< std::vector< std::byte >, JSException > bufferBytes(
	const JSValueHandle& buffer,
	const std::uint64_t offset,
	const std::optional< std::uint64_t > length )
{
	const auto& context { buffer.context() };
	std::size_t size {};
	const auto* data { JS_GetArrayBuffer( context.get(), &size, buffer.get() ) };
	if ( !data ) return std::unexpected { JSException::take( context ) };

	if ( offset > size )
		return std::unexpected { JSException::typeError( context, "Buffer view exceeds its backing buffer" ) };

	const auto count { length.value_or( size - offset ) };
	if ( count > size - offset )
		return std::unexpected { JSException::typeError( context, "Buffer view exceeds its backing buffer" ) };

	const auto bytes { std::as_bytes( std::span { data + offset, static_cast< std::size_t >( count ) } ) };
	return std::vector< std::byte > { bytes.begin(), bytes.end() };
}

static std::expected< std::vector< std::byte >, JSException > viewBytes( const JSObject& view )
{
	auto buffer_e { view.getProperty( "buffer" ) };
	if ( !buffer_e.has_value() ) return std::unexpected { std::move( buffer_e.error() ) };

	auto offset_e { indexProperty( view, "byteOffset" ) };
	if ( !offset_e.has_value() ) return std::unexpected { std::move( offset_e.error() ) };

	auto length_e { indexProperty( view, "byteLength" ) };
	if ( !length_e.has_value() ) return std::unexpected { std::move( length_e.error() ) };

	return bufferBytes( *buffer_e, *offset_e, *length_e );
}

static std::expected< bool, JSException > isArrayBuffer( const JSValueHandle& value, const JSObject& constructor )
{
	const auto result { JS_IsInstanceOf( value.context().get(), value.get(), constructor.get() ) };
	if ( result < 0 ) return std::unexpected { JSException::take( value.context() ) };

	return result == 1;
}

static std::expected< bool, JSException > isBufferView( const JSValueHandle& value, const JSObject& constructor )
{
	auto is_view_e { constructor.getMethod( "isView" ) };
	if ( !is_view_e.has_value() ) return std::unexpected { std::move( is_view_e.error() ) };

	JSValueConst arguments[] { value.get() };
	return is_view_e->call( 1, arguments ).transform( []( const JSValueHandle& result ) { return result.toBool(); } );
}

std::expected< std::optional< std::vector< std::byte > >, JSException > bufferSourceBytes( const JSValueHandle& value )
{
	if ( !value.isObject() ) return std::nullopt;

	auto array_buffer_e {
		JSObject::global( value.context() )
			.and_then( []( const JSObject& global ) { return global.getProperty( "ArrayBuffer" ); } )
			.and_then( JSObject::fromValue )
	};
	if ( !array_buffer_e.has_value() ) return std::unexpected { std::move( array_buffer_e.error() ) };

	auto& array_buffer { *array_buffer_e };
	auto buffer_e { isArrayBuffer( value, array_buffer ) };
	if ( !buffer_e.has_value() ) return std::unexpected { std::move( buffer_e.error() ) };

	if ( *buffer_e ) return bufferBytes( value, 0, std::nullopt );

	auto view_e { isBufferView( value, array_buffer ) };
	if ( !view_e.has_value() ) return std::unexpected { std::move( view_e.error() ) };

	if ( !*view_e ) return std::nullopt;

	return JSObject::fromValue( value.duplicate() ).and_then( viewBytes );
}

} // namespace idhan::js
