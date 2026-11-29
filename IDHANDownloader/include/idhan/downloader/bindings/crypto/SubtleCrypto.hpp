#pragma once

#include <optional>

#include "idhan/downloader/bindings/reflect/Method.hpp"
#include "idhan/downloader/handles/JSValueHandle.hpp"

namespace idhan::js::crypto
{

class SubtleCrypto
{
  public:

	[[= Method( "digest" )]] JSValueHandle digest( JSValueHandle algorithm, JSValueHandle data ) const;

	[[= Method( "importKey" )]] JSValueHandle importKey(
		JSValueHandle format,
		JSValueHandle key_data,
		JSValueHandle algorithm,
		JSValueHandle extractable,
		JSValueHandle usages ) const;

	[[= Method( "exportKey" )]] JSValueHandle exportKey( JSValueHandle format, JSValueHandle key ) const;

	[[= Method( "encrypt" )]] JSValueHandle encrypt( JSValueHandle algorithm, JSValueHandle key, JSValueHandle data )
		const;

	[[= Method( "decrypt" )]] JSValueHandle decrypt( JSValueHandle algorithm, JSValueHandle key, JSValueHandle data )
		const;

	[[= Method( "sign" )]] JSValueHandle sign( JSValueHandle algorithm, JSValueHandle key, JSValueHandle data ) const;

	[[= Method( "verify" )]] JSValueHandle verify(
		JSValueHandle algorithm,
		JSValueHandle key,
		JSValueHandle signature,
		JSValueHandle data ) const;

	[[= Method( "deriveBits" )]] JSValueHandle deriveBits(
		JSValueHandle algorithm,
		JSValueHandle key,
		std::optional< JSValueHandle > length ) const;
};

} // namespace idhan::js::crypto
