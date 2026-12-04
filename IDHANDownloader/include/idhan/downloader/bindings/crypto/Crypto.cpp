#include "Crypto.hpp"

#include <array>
#include <cstddef>
#include <format>
#include <span>
#include <stdexcept>
#include <utility>

#include "CryptoKey.hpp"
#include "CryptoOperations.hpp"
#include "DOMError.hpp"
#include "KeyAlgorithm.hpp"
#include "idhan/downloader/IDHANJSRuntime.hpp"
#include "idhan/downloader/bindings/conversions/convertFromNative.hpp"
#include "idhan/downloader/bindings/reflect/install.hpp"
#include "idhan/downloader/handles/JSObject.hpp"

namespace idhan::js::crypto
{

static constexpr std::size_t max_random_bytes { 65536 };

std::expected< JSValueHandle, JSException > Crypto::getRandomValues( JSValueHandle array ) const
{
	const auto& context { array.context() };
	auto* ctx { context.get() };
	const auto runtime { IDHANJSRuntime::fromContext( ctx ) };

	if ( !runtime->bufferSourceIntrinsics().isIntegerTypedArray( array ) )
		return std::unexpected {
			domError( context, "TypeMismatchError", "getRandomValues requires an integer typed array" )
		};

	std::size_t offset {};
	std::size_t length {};
	const JSValueHandle buffer { context, JS_GetTypedArrayBuffer( ctx, array.get(), &offset, &length, nullptr ) };
	if ( buffer.isException() ) return std::unexpected { JSException::take( context ) };

	if ( length > max_random_bytes )
		return std::unexpected {
			domError( context, "QuotaExceededError", "getRandomValues accepts at most 65536 bytes" )
		};

	std::size_t size {};
	auto* data { JS_GetArrayBuffer( ctx, &size, buffer.get() ) };
	if ( !data ) return std::unexpected { JSException::take( context ) };

	if ( offset > size ) return std::unexpected { JSException::typeError( context, "Typed array exceeds its buffer" ) };

	if ( length > size - offset )
		return std::unexpected { JSException::typeError( context, "Typed array exceeds its buffer" ) };

	if ( !fillRandom( std::as_writable_bytes( std::span { data + offset, length } ) ) )
		return std::unexpected { domError( context, "OperationError", "The random number generator failed" ) };

	return std::move( array );
}

std::string Crypto::randomUUID() const
{
	std::array< std::byte, 16 > bytes {};
	if ( !fillRandom( bytes ) ) throw std::runtime_error { "The random number generator failed" };

	bytes[ 6 ] = ( bytes[ 6 ] & std::byte { 0x0F } ) | std::byte { 0x40 };
	bytes[ 8 ] = ( bytes[ 8 ] & std::byte { 0x3F } ) | std::byte { 0x80 };
	std::string text {};
	for ( std::size_t index {}; index < bytes.size(); ++index )
	{
		const bool separated { index == 4 || index == 6 || index == 8 || index == 10 };
		if ( separated ) text += '-';

		text += std::format( "{:02x}", std::to_integer< unsigned >( bytes[ index ] ) );
	}

	return text;
}

std::expected< void, JSException > installCrypto( const std::shared_ptr< IDHANJSRuntime >& runtime )
{
	auto algorithm_class_e { registerBindingClass< KeyAlgorithm >( runtime, "KeyAlgorithm" ) };
	if ( !algorithm_class_e.has_value() ) return std::unexpected { std::move( algorithm_class_e.error() ) };

	auto algorithm_prototype_e { JSObject::create( runtime->sharedContext() ) };
	if ( !algorithm_prototype_e.has_value() ) return std::unexpected { std::move( algorithm_prototype_e.error() ) };

	const auto& algorithm_prototype { *algorithm_prototype_e };
	auto algorithm_bindings_e { installPrototypeBindings< KeyAlgorithm >( algorithm_prototype ) };
	if ( !algorithm_bindings_e.has_value() ) return std::unexpected { std::move( algorithm_bindings_e.error() ) };

	auto algorithm_proto_e { runtime->setClassProto( *algorithm_class_e, algorithm_prototype ) };
	if ( !algorithm_proto_e.has_value() ) return std::unexpected { std::move( algorithm_proto_e.error() ) };

	auto key_e { installClassBindings< CryptoKey >( runtime ) };
	if ( !key_e.has_value() ) return std::unexpected { std::move( key_e.error() ) };

	auto subtle_e { installClassBindings< SubtleCrypto >( runtime ) };
	if ( !subtle_e.has_value() ) return std::unexpected { std::move( subtle_e.error() ) };

	auto crypto_e { installClassBindings< Crypto >( runtime ) };
	if ( !crypto_e.has_value() ) return std::unexpected { std::move( crypto_e.error() ) };

	auto instance_e { JSObject::fromValue(
		runtime->wrap( js::convertFromNative( runtime->context(), std::make_shared< Crypto >() ) ) ) };
	if ( !instance_e.has_value() ) return std::unexpected { std::move( instance_e.error() ) };

	auto global_e { JSObject::global( runtime->sharedContext() ) };
	if ( !global_e.has_value() ) return std::unexpected { std::move( global_e.error() ) };

	return global_e->defineProperty( "crypto", *instance_e );
}

} // namespace idhan::js::crypto
