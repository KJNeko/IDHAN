#include "BufferSource.hpp"

#include <algorithm>
#include <cstdint>
#include <span>
#include <utility>

#include "idhan/downloader/IDHANJSRuntime.hpp"
#include "idhan/downloader/handles/ScopedJSAtom.hpp"

namespace idhan::js
{

static std::expected< JSValueHandle, JSException > ownGetter( const JSValueHandle& prototype, const char* name )
{
	const auto& context { prototype.context() };
	const ScopedJSAtom atom { context, JS_NewAtom( context.get(), name ) };
	if ( atom.get() == JS_ATOM_NULL ) return std::unexpected { JSException::take( context ) };

	JSPropertyDescriptor descriptor {};
	const auto status { JS_GetOwnProperty( context.get(), &descriptor, prototype.get(), atom.get() ) };
	if ( status < 0 ) return std::unexpected { JSException::take( context ) };
	if ( status == 0 ) return std::unexpected { JSException { "Missing built-in DataView getter" } };

	const JSValueHandle value { context, descriptor.value };
	const JSValueHandle setter { context, descriptor.setter };
	JSValueHandle getter { context, descriptor.getter };
	if ( !getter.isFunction() ) return std::unexpected { JSException { "Invalid built-in DataView getter" } };

	return getter;
}

std::expected< void, JSException > BufferSourceIntrinsics::initialize( const std::shared_ptr< JSContext >& context )
{
	auto* ctx { context.get() };
	const std::uint8_t byte {};
	const JSValueHandle buffer { context, JS_NewArrayBufferCopy( ctx, &byte, 1 ) };
	if ( buffer.isException() ) return std::unexpected { JSException::take( context ) };

	const JSValueHandle global { context, JS_GetGlobalObject( ctx ) };
	const JSValueHandle constructor { context, JS_GetPropertyStr( ctx, global.get(), "DataView" ) };
	if ( constructor.isException() ) return std::unexpected { JSException::take( context ) };

	JSValueConst arguments[] { buffer.get() };
	const JSValueHandle view { context, JS_CallConstructor( ctx, constructor.get(), 1, arguments ) };
	if ( view.isException() ) return std::unexpected { JSException::take( context ) };

	const JSValueHandle prototype { context, JS_GetPrototype( ctx, view.get() ) };
	if ( prototype.isException() ) return std::unexpected { JSException::take( context ) };

	auto buffer_getter { ownGetter( prototype, "buffer" ) };
	if ( !buffer_getter ) return std::unexpected { std::move( buffer_getter.error() ) };

	auto offset_getter { ownGetter( prototype, "byteOffset" ) };
	if ( !offset_getter ) return std::unexpected { std::move( offset_getter.error() ) };

	auto length_getter { ownGetter( prototype, "byteLength" ) };
	if ( !length_getter ) return std::unexpected { std::move( length_getter.error() ) };

	JSValueConst length[] { JS_NewInt32( ctx, 0 ) };
	for ( std::size_t type {}; type < m_typed_arrays.size(); ++type )
	{
		const JSValueHandle sample {
			context, JS_NewTypedArray( ctx, 1, length, static_cast< JSTypedArrayEnum >( type ) )
		};
		if ( sample.isException() ) return std::unexpected { JSException::take( context ) };

		m_typed_arrays[ type ] = JS_GetClassID( sample.get() );
	}

	m_array_buffer = JS_GetClassID( buffer.get() );
	m_data_view = JS_GetClassID( view.get() );
	m_view_buffer = std::move( *buffer_getter );
	m_view_offset = std::move( *offset_getter );
	m_view_length = std::move( *length_getter );
	return {};
}

bool BufferSourceIntrinsics::isIntegerTypedArray( const JSValueHandle& value ) const
{
	// QuickJS lists the integer variants before the floating-point variants.
	const auto integer_arrays { std::span { m_typed_arrays }.first< JS_TYPED_ARRAY_FLOAT16 >() };
	return value.isObject() && std::ranges::contains( integer_arrays, JS_GetClassID( value.get() ) );
}

static std::expected< std::uint64_t, JSException > viewIndex( const JSValueHandle& view, const JSValueHandle& getter )
{
	const auto& context { view.context() };
	const JSValueHandle value { context, JS_Call( context.get(), getter.get(), view.get(), 0, nullptr ) };
	if ( value.isException() ) return std::unexpected { JSException::take( context ) };

	std::uint64_t index {};
	if ( JS_ToIndex( context.get(), &index, value.get() ) < 0 ) return std::unexpected { JSException::take( context ) };

	return index;
}

static std::expected< std::span< std::byte >, JSException > bufferSpan(
	const JSValueHandle& buffer,
	const std::uint64_t offset,
	const std::optional< std::uint64_t > length )
{
	const auto& context { buffer.context() };
	std::size_t size {};
	auto* data { JS_GetArrayBuffer( context.get(), &size, buffer.get() ) };
	if ( !data ) return std::unexpected { JSException::take( context ) };

	if ( offset > size )
		return std::unexpected { JSException::typeError( context, "Buffer view exceeds its backing buffer" ) };

	const auto count { length.value_or( size - offset ) };
	if ( count > size - offset )
		return std::unexpected { JSException::typeError( context, "Buffer view exceeds its backing buffer" ) };

	return std::as_writable_bytes( std::span { data + offset, static_cast< std::size_t >( count ) } );
}

static std::vector< std::byte > copyBytes( const std::span< const std::byte > bytes )
{
	return { bytes.begin(), bytes.end() };
}

static std::expected< std::vector< std::byte >, JSException > bufferBytes(
	const JSValueHandle& buffer,
	const std::uint64_t offset,
	const std::optional< std::uint64_t > length )
{
	return bufferSpan( buffer, offset, length ).transform( copyBytes );
}

std::expected< std::span< std::byte >, JSException > typedArrayBytes( const JSValueHandle& array )
{
	const auto& context { array.context() };
	std::size_t offset {};
	std::size_t length {};
	const JSValueHandle buffer {
		context, JS_GetTypedArrayBuffer( context.get(), array.get(), &offset, &length, nullptr )
	};
	if ( buffer.isException() ) return std::unexpected { JSException::take( context ) };

	return bufferSpan( buffer, offset, length );
}

JSValue newArrayBuffer( JSContext* ctx, const std::span< const std::byte > bytes )
{
	return JS_NewArrayBufferCopy( ctx, reinterpret_cast< const std::uint8_t* >( bytes.data() ), bytes.size() );
}

JSValue convertFromNative( JSContext* ctx, ArrayBufferBytes&& buffer )
{
	return newArrayBuffer( ctx, buffer.bytes );
}

std::expected< std::optional< std::vector< std::byte > >, JSException > BufferSourceIntrinsics::bytes(
	const JSValueHandle& value ) const
{
	const auto& context { value.context() };
	auto* ctx { context.get() };
	const auto class_id { JS_GetClassID( value.get() ) };
	if ( class_id == m_array_buffer ) return bufferBytes( value, 0, std::nullopt );

	if ( std::ranges::contains( m_typed_arrays, class_id ) ) return typedArrayBytes( value ).transform( copyBytes );

	if ( class_id != m_data_view ) return std::nullopt;

	const JSValueHandle buffer { context, JS_Call( ctx, m_view_buffer.get(), value.get(), 0, nullptr ) };
	if ( buffer.isException() ) return std::unexpected { JSException::take( context ) };

	auto offset_e { viewIndex( value, m_view_offset ) };
	if ( !offset_e ) return std::unexpected { std::move( offset_e.error() ) };

	auto length_e { viewIndex( value, m_view_length ) };
	if ( !length_e ) return std::unexpected { std::move( length_e.error() ) };

	return bufferBytes( buffer, *offset_e, *length_e );
}

std::expected< std::optional< std::vector< std::byte > >, JSException > bufferSourceBytes( const JSValueHandle& value )
{
	if ( !value.isObject() ) return std::nullopt;

	return IDHANJSRuntime::fromContext( value.context().get() )->bufferSourceIntrinsics().bytes( value );
}

} // namespace idhan::js
