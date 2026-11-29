#include "SubtleCrypto.hpp"

#include <folly/coro/Task.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <format>
#include <limits>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "CryptoKey.hpp"
#include "CryptoOperations.hpp"
#include "DOMError.hpp"
#include "idhan/downloader/IDHANJSRuntime.hpp"
#include "idhan/downloader/bindings/conversions/BufferSource.hpp"
#include "idhan/downloader/bindings/conversions/convertFromNative.hpp"
#include "idhan/downloader/bindings/fetch/StreamPromise.hpp"
#include "idhan/downloader/bindings/promise/startPromise.hpp"
#include "idhan/downloader/bindings/reflect/BindingHandle.hpp"
#include "idhan/downloader/handles/JSArray.hpp"
#include "idhan/downloader/handles/JSObject.hpp"

namespace idhan::js::crypto
{

static constexpr std::array< std::string_view, 8 > key_usages {
	{ "encrypt", "decrypt", "sign", "verify", "deriveKey", "deriveBits", "wrapKey", "unwrapKey" }
};
static constexpr std::array< std::string_view, 4 > aes_usages { { "encrypt", "decrypt", "wrapKey", "unwrapKey" } };
static constexpr std::array< std::string_view, 2 > hmac_usages { { "sign", "verify" } };
static constexpr std::array< std::string_view, 2 > pbkdf2_usages { { "deriveKey", "deriveBits" } };
static constexpr std::array< std::uint32_t, 7 > gcm_tag_lengths { { 32, 64, 96, 104, 112, 120, 128 } };
static constexpr std::size_t aes_block_bytes { 16 };

static JSValue convertFromNative( JSContext* ctx, std::expected< std::vector< std::byte >, OperationError >&& result )
{
	if ( !result.has_value() )
	{
		const auto context { IDHANJSRuntime::fromContext( ctx )->sharedContext() };
		return domError( context, "OperationError", result.error().message ).raise( ctx );
	}

	const auto& bytes { *result };
	return JS_NewArrayBufferCopy( ctx, reinterpret_cast< const std::uint8_t* >( bytes.data() ), bytes.size() );
}

static JSValue convertFromNative( JSContext* ctx, std::expected< bool, OperationError >&& result )
{
	if ( !result.has_value() )
	{
		const auto context { IDHANJSRuntime::fromContext( ctx )->sharedContext() };
		return domError( context, "OperationError", result.error().message ).raise( ctx );
	}

	return JS_NewBool( ctx, *result );
}

template < typename Operation >
static folly::coro::Task< std::invoke_result_t< Operation& > > perform( Operation operation )
{
	co_return operation();
}

template < typename Operation >
static JSValueHandle startOperation( const std::shared_ptr< JSContext >& context, Operation operation )
{
	return JSValueHandle { context, startPromise( context.get(), perform( std::move( operation ) ), {} ) };
}

static JSValueHandle settle(
	const std::shared_ptr< JSContext >& context,
	std::expected< JSValueHandle, JSException > promise_e )
{
	if ( promise_e.has_value() ) return std::move( *promise_e );

	return fetch::completeStreamPromise( context, std::unexpected { std::move( promise_e.error() ) } );
}

static std::expected< JSValueHandle, JSException > member( const JSValueHandle& dictionary, const char* name )
{
	if ( !dictionary.isObject() ) return JSValueHandle { dictionary.context(), JS_UNDEFINED };

	return JSObject::fromValue( dictionary.duplicate() )
	    .and_then( [ name ]( const JSObject& object ) { return object.getProperty( name ); } );
}

static std::expected< CryptoAlgorithm, JSException > algorithmOf( const JSValueHandle& identifier )
{
	const auto& context { identifier.context() };
	auto name_e { identifier.isObject() ? member( identifier, "name" ) :
	                                      std::expected< JSValueHandle, JSException > { identifier.duplicate() } };
	if ( !name_e.has_value() ) return std::unexpected { std::move( name_e.error() ) };

	if ( name_e->isUndefined() )
		return std::unexpected { JSException::typeError( context, "The algorithm has no name" ) };

	auto text_e { name_e->toString() };
	if ( !text_e.has_value() ) return std::unexpected { std::move( text_e.error() ) };

	const auto algorithm { findAlgorithm( *text_e ) };
	if ( !algorithm )
		return std::unexpected {
			domError( context, "NotSupportedError", std::format( "Unrecognized algorithm {}", *text_e ) )
		};

	return *algorithm;
}

static std::expected< CryptoAlgorithm, JSException > hashOf( const JSValueHandle& dictionary )
{
	const auto& context { dictionary.context() };
	auto hash_e { member( dictionary, "hash" ) };
	if ( !hash_e.has_value() ) return std::unexpected { std::move( hash_e.error() ) };

	if ( hash_e->isUndefined() )
		return std::unexpected { JSException::typeError( context, "A hash algorithm is required" ) };

	auto algorithm_e { algorithmOf( *hash_e ) };
	if ( !algorithm_e.has_value() ) return std::unexpected { std::move( algorithm_e.error() ) };

	if ( !isDigest( *algorithm_e ) )
		return std::unexpected {
			domError( context, "NotSupportedError", std::format( "{} is not a hash", algorithmName( *algorithm_e ) ) )
		};

	return *algorithm_e;
}

static std::expected< std::vector< std::byte >, JSException > requiredBytes(
	const JSValueHandle& value,
	const std::string_view name )
{
	auto bytes_e { bufferSourceBytes( value ) };
	if ( !bytes_e.has_value() ) return std::unexpected { std::move( bytes_e.error() ) };

	auto& bytes { *bytes_e };
	if ( !bytes )
	{
		const auto message { std::format( "{} must be an ArrayBuffer or ArrayBuffer view", name ) };
		return std::unexpected { JSException::typeError( value.context(), message.c_str() ) };
	}

	return std::move( *bytes );
}

static std::expected< std::vector< std::byte >, JSException > memberBytes(
	const JSValueHandle& dictionary,
	const char* name )
{
	return member( dictionary, name )
	    .and_then( [ name ]( const JSValueHandle& value ) { return requiredBytes( value, name ); } );
}

static std::expected< std::uint32_t, JSException > toUnsigned( const JSValueHandle& value, const std::string_view name )
{
	double number {};
	if ( JS_ToFloat64( value.context().get(), &number, value.get() ) < 0 )
		return std::unexpected { JSException::take( value.context() ) };

	const bool representable {
		std::isfinite( number ) && number >= 0 && number <= std::numeric_limits< std::uint32_t >::max()
	};
	if ( !representable )
	{
		const auto message { std::format( "{} must be an unsigned 32-bit integer", name ) };
		return std::unexpected { JSException::typeError( value.context(), message.c_str() ) };
	}

	return static_cast< std::uint32_t >( number );
}

static std::expected< std::optional< std::uint32_t >, JSException > unsignedMember(
	const JSValueHandle& dictionary,
	const char* name )
{
	auto value_e { member( dictionary, name ) };
	if ( !value_e.has_value() ) return std::unexpected { std::move( value_e.error() ) };

	if ( value_e->isUndefined() ) return std::nullopt;

	return toUnsigned( *value_e, name );
}

static std::expected< std::uint32_t, JSException > requiredUnsignedMember(
	const JSValueHandle& dictionary,
	const char* name )
{
	auto value_e { unsignedMember( dictionary, name ) };
	if ( !value_e.has_value() ) return std::unexpected { std::move( value_e.error() ) };

	auto& value { *value_e };
	if ( !value )
	{
		const auto message { std::format( "{} is required", name ) };
		return std::unexpected { JSException::typeError( dictionary.context(), message.c_str() ) };
	}

	return *value;
}

static std::expected< std::shared_ptr< CryptoKey >, JSException > usableKey(
	const JSValueHandle& value,
	const CryptoAlgorithm algorithm,
	const std::string_view usage )
{
	const auto& context { value.context() };
	const auto* handle { bindingHandle< CryptoKey >( value.get() ) };
	if ( !handle ) return std::unexpected { JSException::typeError( context, "Expected a CryptoKey" ) };

	const auto& key { handle->m_instance };
	if ( key->m_kind != algorithm )
		return std::unexpected { domError(
			context, "InvalidAccessError", std::format( "The key is not an {} key", algorithmName( algorithm ) ) ) };

	const bool permitted { std::ranges::contains( key->m_usages, usage ) };
	if ( !permitted )
		return std::unexpected {
			domError( context, "InvalidAccessError", std::format( "The key does not permit {}", usage ) )
		};

	return key;
}

static std::expected< std::vector< std::string >, JSException > usagesOf(
	const JSValueHandle& value,
	const std::span< const std::string_view > allowed )
{
	const auto& context { value.context() };
	auto array_e { JSArray::fromValue( value.duplicate() ) };
	if ( !array_e.has_value() ) return std::unexpected { std::move( array_e.error() ) };

	auto& array { *array_e };
	auto length_value_e { array.getProperty( "length" ) };
	if ( !length_value_e.has_value() ) return std::unexpected { std::move( length_value_e.error() ) };

	std::uint32_t length {};
	if ( JS_ToUint32( context.get(), &length, length_value_e->get() ) < 0 )
		return std::unexpected { JSException::take( context ) };

	std::vector< std::string > usages {};
	for ( std::uint32_t index {}; index < length; ++index )
	{
		auto usage_e {
			array.getElement( index ).and_then( []( const JSValueHandle& element ) { return element.toString(); } )
		};
		if ( !usage_e.has_value() ) return std::unexpected { std::move( usage_e.error() ) };

		auto& usage { *usage_e };
		if ( !std::ranges::contains( key_usages, usage ) )
		{
			const auto message { std::format( "{} is not a key usage", usage ) };
			return std::unexpected { JSException::typeError( context, message.c_str() ) };
		}

		if ( !std::ranges::contains( allowed, usage ) )
			return std::unexpected {
				domError( context, "SyntaxError", std::format( "{} is not a valid usage for this key", usage ) )
			};

		if ( std::ranges::contains( usages, usage ) ) continue;

		usages.push_back( std::move( usage ) );
	}

	return usages;
}

static std::span< const std::string_view > allowedUsages( const CryptoAlgorithm algorithm )
{
	if ( isAes( algorithm ) ) return aes_usages;

	if ( algorithm == CryptoAlgorithm::hmac ) return hmac_usages;

	if ( algorithm == CryptoAlgorithm::pbkdf2 ) return pbkdf2_usages;

	return {};
}

static std::expected< void, JSException > configureAesKey( CryptoKey& key, const std::shared_ptr< JSContext >& context )
{
	const auto size { key.m_material.size() };
	const bool valid_size { size == 16 || size == 24 || size == 32 };
	if ( !valid_size )
		return std::unexpected { domError( context, "DataError", "AES keys must be 128, 192 or 256 bits" ) };

	key.m_algorithm->m_length = static_cast< std::uint32_t >( size * 8 );
	return {};
}

static std::expected< void, JSException > configureHmacKey( CryptoKey& key, const JSValueHandle& algorithm )
{
	const auto& context { algorithm.context() };
	auto hash_e { hashOf( algorithm ) };
	if ( !hash_e.has_value() ) return std::unexpected { std::move( hash_e.error() ) };

	if ( key.m_material.empty() )
		return std::unexpected { domError( context, "DataError", "HMAC keys cannot be empty" ) };

	auto length_e { unsignedMember( algorithm, "length" ) };
	if ( !length_e.has_value() ) return std::unexpected { std::move( length_e.error() ) };

	const auto bits { static_cast< std::uint32_t >( key.m_material.size() * 8 ) };
	const auto length { length_e->value_or( bits ) };
	if ( length > bits ) return std::unexpected { domError( context, "DataError", "The HMAC length exceeds the key" ) };

	if ( length <= bits - 8 )
		return std::unexpected { domError( context, "DataError", "The HMAC length is shorter than the key" ) };

	const auto hash { *hash_e };
	key.m_hash = hash;
	key.m_algorithm->m_length = length;
	key.m_algorithm->m_hash = std::make_shared< KeyAlgorithm >( KeyAlgorithm {
		.m_name = std::string { algorithmName( hash ) } } );
	return {};
}

static std::expected< void, JSException > configureKey( CryptoKey& key, const JSValueHandle& algorithm )
{
	const auto& context { algorithm.context() };
	if ( isAes( key.m_kind ) ) return configureAesKey( key, context );

	if ( key.m_kind == CryptoAlgorithm::hmac ) return configureHmacKey( key, algorithm );

	if ( key.m_kind != CryptoAlgorithm::pbkdf2 )
		return std::unexpected { domError(
			context, "NotSupportedError", std::format( "{} keys cannot be imported", algorithmName( key.m_kind ) ) ) };

	if ( key.m_extractable )
		return std::unexpected { domError( context, "SyntaxError", "PBKDF2 keys cannot be extractable" ) };

	return {};
}

static std::expected< void, JSException > requireRawFormat( const JSValueHandle& format )
{
	auto format_e { format.toString() };
	if ( !format_e.has_value() ) return std::unexpected { std::move( format_e.error() ) };

	if ( *format_e != "raw" )
		return std::unexpected { domError(
			format.context(), "NotSupportedError", std::format( "The {} key format is not supported", *format_e ) ) };

	return {};
}

static std::expected< JSValueHandle, JSException > startDigest(
	const JSValueHandle& algorithm,
	const JSValueHandle& data )
{
	auto hash_e { algorithmOf( algorithm ) };
	if ( !hash_e.has_value() ) return std::unexpected { std::move( hash_e.error() ) };

	const auto hash { *hash_e };
	if ( !isDigest( hash ) )
		return std::unexpected { domError(
			algorithm.context(), "NotSupportedError", std::format( "{} is not a digest", algorithmName( hash ) ) ) };

	auto bytes_e { requiredBytes( data, "data" ) };
	if ( !bytes_e.has_value() ) return std::unexpected { std::move( bytes_e.error() ) };

	return startOperation(
		algorithm.context(), [ hash, bytes = std::move( *bytes_e ) ] { return crypto::digest( hash, bytes ); } );
}

static std::expected< JSValueHandle, JSException > startImportKey(
	const JSValueHandle& format,
	const JSValueHandle& key_data,
	const JSValueHandle& algorithm,
	const JSValueHandle& extractable,
	const JSValueHandle& usages )
{
	const auto& context { algorithm.context() };
	auto format_e { requireRawFormat( format ) };
	if ( !format_e.has_value() ) return std::unexpected { std::move( format_e.error() ) };

	auto kind_e { algorithmOf( algorithm ) };
	if ( !kind_e.has_value() ) return std::unexpected { std::move( kind_e.error() ) };

	const auto kind { *kind_e };
	auto usages_e { usagesOf( usages, allowedUsages( kind ) ) };
	if ( !usages_e.has_value() ) return std::unexpected { std::move( usages_e.error() ) };

	auto material_e { requiredBytes( key_data, "keyData" ) };
	if ( !material_e.has_value() ) return std::unexpected { std::move( material_e.error() ) };

	auto key { std::make_shared< CryptoKey >() };
	key->m_kind = kind;
	key->m_extractable = extractable.toBool();
	key->m_material = std::move( *material_e );
	key->m_usages = std::move( *usages_e );
	key->m_algorithm = std::make_shared< KeyAlgorithm >( KeyAlgorithm {
		.m_name = std::string { algorithmName( kind ) } } );
	auto configured_e { configureKey( *key, algorithm ) };
	if ( !configured_e.has_value() ) return std::unexpected { std::move( configured_e.error() ) };

	if ( key->m_usages.empty() )
		return std::unexpected { domError( context, "SyntaxError", "A key must have at least one usage" ) };

	JSValueHandle wrapped { context, js::convertFromNative( context.get(), std::move( key ) ) };
	if ( wrapped.isException() ) return std::unexpected { JSException::take( context ) };

	return fetch::completeStreamPromise( context, std::move( wrapped ) );
}

static std::expected< JSValueHandle, JSException > startExportKey(
	const JSValueHandle& format,
	const JSValueHandle& key_value )
{
	const auto& context { key_value.context() };
	auto format_e { requireRawFormat( format ) };
	if ( !format_e.has_value() ) return std::unexpected { std::move( format_e.error() ) };

	const auto* handle { bindingHandle< CryptoKey >( key_value.get() ) };
	if ( !handle ) return std::unexpected { JSException::typeError( context, "Expected a CryptoKey" ) };

	const auto& key { *handle->m_instance };
	if ( !key.m_extractable )
		return std::unexpected { domError( context, "InvalidAccessError", "The key is not extractable" ) };

	const auto* bytes { reinterpret_cast< const std::uint8_t* >( key.m_material.data() ) };
	JSValueHandle buffer { context, JS_NewArrayBufferCopy( context.get(), bytes, key.m_material.size() ) };
	if ( buffer.isException() ) return std::unexpected { JSException::take( context ) };

	return fetch::completeStreamPromise( context, std::move( buffer ) );
}

static std::expected< JSValueHandle, JSException > startAesCbc(
	const CipherDirection direction,
	const JSValueHandle& algorithm,
	std::vector< std::byte > key,
	std::vector< std::byte > data )
{
	auto iv_e { memberBytes( algorithm, "iv" ) };
	if ( !iv_e.has_value() ) return std::unexpected { std::move( iv_e.error() ) };

	if ( iv_e->size() != aes_block_bytes )
		return std::unexpected { domError( algorithm.context(), "OperationError", "AES-CBC requires a 16-byte iv" ) };

	return startOperation(
		algorithm.context(),
		[ direction, key = std::move( key ), iv = std::move( *iv_e ), data = std::move( data ) ]
		{ return aesCbc( direction, key, iv, data ); } );
}

static std::expected< JSValueHandle, JSException > startAesCtr(
	const JSValueHandle& algorithm,
	std::vector< std::byte > key,
	std::vector< std::byte > data )
{
	const auto& context { algorithm.context() };
	auto counter_e { memberBytes( algorithm, "counter" ) };
	if ( !counter_e.has_value() ) return std::unexpected { std::move( counter_e.error() ) };

	if ( counter_e->size() != aes_block_bytes )
		return std::unexpected { domError( context, "OperationError", "AES-CTR requires a 16-byte counter" ) };

	auto length_e { requiredUnsignedMember( algorithm, "length" ) };
	if ( !length_e.has_value() ) return std::unexpected { std::move( length_e.error() ) };

	const auto length { *length_e };
	const bool valid_length { length >= 1 && length <= 128 };
	if ( !valid_length )
		return std::unexpected { domError( context, "OperationError", "The counter length must be 1 to 128 bits" ) };

	return startOperation(
		context,
		[ length, key = std::move( key ), counter = std::move( *counter_e ), data = std::move( data ) ]
		{ return aesCtr( key, counter, length, data ); } );
}

static std::expected< JSValueHandle, JSException > startAesGcm(
	const CipherDirection direction,
	const JSValueHandle& algorithm,
	std::vector< std::byte > key,
	std::vector< std::byte > data )
{
	const auto& context { algorithm.context() };
	auto iv_e { memberBytes( algorithm, "iv" ) };
	if ( !iv_e.has_value() ) return std::unexpected { std::move( iv_e.error() ) };

	if ( iv_e->empty() ) return std::unexpected { domError( context, "OperationError", "AES-GCM requires an iv" ) };

	auto additional_value_e { member( algorithm, "additionalData" ) };
	if ( !additional_value_e.has_value() ) return std::unexpected { std::move( additional_value_e.error() ) };

	std::vector< std::byte > additional_data {};
	if ( !additional_value_e->isUndefined() )
	{
		auto additional_e { requiredBytes( *additional_value_e, "additionalData" ) };
		if ( !additional_e.has_value() ) return std::unexpected { std::move( additional_e.error() ) };

		additional_data = std::move( *additional_e );
	}

	auto tag_length_e { unsignedMember( algorithm, "tagLength" ) };
	if ( !tag_length_e.has_value() ) return std::unexpected { std::move( tag_length_e.error() ) };

	const auto tag_length { tag_length_e->value_or( 128 ) };
	if ( !std::ranges::contains( gcm_tag_lengths, tag_length ) )
		return std::unexpected { domError( context, "OperationError", "The AES-GCM tag length is not supported" ) };

	return startOperation(
		context,
		[ direction,
		  tag_bytes = tag_length / 8,
		  key = std::move( key ),
		  iv = std::move( *iv_e ),
		  additional_data = std::move( additional_data ),
		  data = std::move( data ) ] { return aesGcm( direction, key, iv, additional_data, tag_bytes, data ); } );
}

static std::expected< JSValueHandle, JSException > startCipher(
	const CipherDirection direction,
	const JSValueHandle& algorithm,
	const JSValueHandle& key_value,
	const JSValueHandle& data )
{
	auto kind_e { algorithmOf( algorithm ) };
	if ( !kind_e.has_value() ) return std::unexpected { std::move( kind_e.error() ) };

	const auto kind { *kind_e };
	if ( !isAes( kind ) )
		return std::unexpected { domError(
			algorithm.context(),
			"NotSupportedError",
			std::format( "{} cannot encrypt or decrypt", algorithmName( kind ) ) ) };

	const auto usage { direction == CipherDirection::encrypt ? "encrypt" : "decrypt" };
	auto key_e { usableKey( key_value, kind, usage ) };
	if ( !key_e.has_value() ) return std::unexpected { std::move( key_e.error() ) };

	auto bytes_e { requiredBytes( data, "data" ) };
	if ( !bytes_e.has_value() ) return std::unexpected { std::move( bytes_e.error() ) };

	auto material { ( *key_e )->m_material };
	if ( kind == CryptoAlgorithm::aes_cbc )
		return startAesCbc( direction, algorithm, std::move( material ), std::move( *bytes_e ) );

	if ( kind == CryptoAlgorithm::aes_ctr )
		return startAesCtr( algorithm, std::move( material ), std::move( *bytes_e ) );

	return startAesGcm( direction, algorithm, std::move( material ), std::move( *bytes_e ) );
}

static std::expected< std::shared_ptr< CryptoKey >, JSException > hmacKey(
	const JSValueHandle& algorithm,
	const JSValueHandle& key_value,
	const std::string_view usage )
{
	auto kind_e { algorithmOf( algorithm ) };
	if ( !kind_e.has_value() ) return std::unexpected { std::move( kind_e.error() ) };

	if ( *kind_e != CryptoAlgorithm::hmac )
		return std::unexpected { domError(
			algorithm.context(),
			"NotSupportedError",
			std::format( "{} cannot sign or verify", algorithmName( *kind_e ) ) ) };

	return usableKey( key_value, CryptoAlgorithm::hmac, usage );
}

static std::expected< JSValueHandle, JSException > startSign(
	const JSValueHandle& algorithm,
	const JSValueHandle& key_value,
	const JSValueHandle& data )
{
	auto key_e { hmacKey( algorithm, key_value, "sign" ) };
	if ( !key_e.has_value() ) return std::unexpected { std::move( key_e.error() ) };

	auto bytes_e { requiredBytes( data, "data" ) };
	if ( !bytes_e.has_value() ) return std::unexpected { std::move( bytes_e.error() ) };

	const auto& key { **key_e };
	return startOperation(
		algorithm.context(),
		[ hash = *key.m_hash, material = key.m_material, bytes = std::move( *bytes_e ) ]
		{ return hmac( hash, material, bytes ); } );
}

static std::expected< JSValueHandle, JSException > startVerify(
	const JSValueHandle& algorithm,
	const JSValueHandle& key_value,
	const JSValueHandle& signature,
	const JSValueHandle& data )
{
	auto key_e { hmacKey( algorithm, key_value, "verify" ) };
	if ( !key_e.has_value() ) return std::unexpected { std::move( key_e.error() ) };

	auto signature_e { requiredBytes( signature, "signature" ) };
	if ( !signature_e.has_value() ) return std::unexpected { std::move( signature_e.error() ) };

	auto bytes_e { requiredBytes( data, "data" ) };
	if ( !bytes_e.has_value() ) return std::unexpected { std::move( bytes_e.error() ) };

	const auto& key { **key_e };
	return startOperation(
		algorithm.context(),
		[ hash = *key.m_hash,
		  material = key.m_material,
		  expected = std::move( *signature_e ),
		  bytes = std::move( *bytes_e ) ] { return verifyHmac( hash, material, expected, bytes ); } );
}

static std::expected< JSValueHandle, JSException > startDeriveBits(
	const JSValueHandle& algorithm,
	const JSValueHandle& key_value,
	const std::optional< JSValueHandle >& length_value )
{
	const auto& context { algorithm.context() };
	auto kind_e { algorithmOf( algorithm ) };
	if ( !kind_e.has_value() ) return std::unexpected { std::move( kind_e.error() ) };

	if ( *kind_e != CryptoAlgorithm::pbkdf2 )
		return std::unexpected {
			domError( context, "NotSupportedError", std::format( "{} cannot derive bits", algorithmName( *kind_e ) ) )
		};

	auto salt_e { memberBytes( algorithm, "salt" ) };
	if ( !salt_e.has_value() ) return std::unexpected { std::move( salt_e.error() ) };

	auto iterations_e { requiredUnsignedMember( algorithm, "iterations" ) };
	if ( !iterations_e.has_value() ) return std::unexpected { std::move( iterations_e.error() ) };

	auto hash_e { hashOf( algorithm ) };
	if ( !hash_e.has_value() ) return std::unexpected { std::move( hash_e.error() ) };

	auto key_e { usableKey( key_value, CryptoAlgorithm::pbkdf2, "deriveBits" ) };
	if ( !key_e.has_value() ) return std::unexpected { std::move( key_e.error() ) };

	const bool has_length { length_value && !length_value->isUndefined() && !length_value->isNull() };
	if ( !has_length ) return std::unexpected { domError( context, "OperationError", "PBKDF2 requires a length" ) };

	auto length_e { toUnsigned( *length_value, "length" ) };
	if ( !length_e.has_value() ) return std::unexpected { std::move( length_e.error() ) };

	if ( *length_e % 8 != 0 )
		return std::unexpected { domError( context, "OperationError", "The length must be a multiple of 8" ) };

	if ( *iterations_e == 0 )
		return std::unexpected { domError( context, "OperationError", "The iteration count must be positive" ) };

	return startOperation(
		context,
		[ hash = *hash_e,
		  password = ( *key_e )->m_material,
		  salt = std::move( *salt_e ),
		  iterations = *iterations_e,
		  bytes = *length_e / 8 ] { return pbkdf2( hash, password, salt, iterations, bytes ); } );
}

JSValueHandle SubtleCrypto::digest( JSValueHandle algorithm, JSValueHandle data ) const
{
	return settle( algorithm.context(), startDigest( algorithm, data ) );
}

JSValueHandle SubtleCrypto::importKey(
	JSValueHandle format,
	JSValueHandle key_data,
	JSValueHandle algorithm,
	JSValueHandle extractable,
	JSValueHandle usages ) const
{
	return settle( format.context(), startImportKey( format, key_data, algorithm, extractable, usages ) );
}

JSValueHandle SubtleCrypto::exportKey( JSValueHandle format, JSValueHandle key ) const
{
	return settle( format.context(), startExportKey( format, key ) );
}

JSValueHandle SubtleCrypto::encrypt( JSValueHandle algorithm, JSValueHandle key, JSValueHandle data ) const
{
	return settle( algorithm.context(), startCipher( CipherDirection::encrypt, algorithm, key, data ) );
}

JSValueHandle SubtleCrypto::decrypt( JSValueHandle algorithm, JSValueHandle key, JSValueHandle data ) const
{
	return settle( algorithm.context(), startCipher( CipherDirection::decrypt, algorithm, key, data ) );
}

JSValueHandle SubtleCrypto::sign( JSValueHandle algorithm, JSValueHandle key, JSValueHandle data ) const
{
	return settle( algorithm.context(), startSign( algorithm, key, data ) );
}

JSValueHandle SubtleCrypto::verify(
	JSValueHandle algorithm,
	JSValueHandle key,
	JSValueHandle signature,
	JSValueHandle data ) const
{
	return settle( algorithm.context(), startVerify( algorithm, key, signature, data ) );
}

JSValueHandle SubtleCrypto::deriveBits(
	JSValueHandle algorithm,
	JSValueHandle key,
	std::optional< JSValueHandle > length ) const
{
	return settle( algorithm.context(), startDeriveBits( algorithm, key, length ) );
}

} // namespace idhan::js::crypto
