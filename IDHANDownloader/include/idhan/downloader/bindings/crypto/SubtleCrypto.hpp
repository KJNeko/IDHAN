#pragma once

#include <optional>

#include "idhan/downloader/bindings/reflect/Method.hpp"
#include "idhan/downloader/bindings/reflect/PromiseResult.hpp"

namespace idhan::js::crypto
{

class SubtleCrypto
{
  public:

	[[= Method( "digest" )]][ [= PromiseResult {}] ] std::expected< JSValueHandle, JSException > digest(
		JSValueHandle algorithm,
		JSValueHandle data ) const;

	[[= Method( "importKey" )]][ [= PromiseResult {}] ] std::expected< JSValueHandle, JSException > importKey(
		JSValueHandle format,
		JSValueHandle key_data,
		JSValueHandle algorithm,
		JSValueHandle extractable,
		JSValueHandle usages ) const;

	[[= Method( "exportKey" )]][ [= PromiseResult {}] ] std::expected< JSValueHandle, JSException > exportKey(
		JSValueHandle format,
		JSValueHandle key ) const;

	[[= Method( "encrypt" )]][ [= PromiseResult {}] ] std::expected< JSValueHandle, JSException > encrypt(
		JSValueHandle algorithm,
		JSValueHandle key,
		JSValueHandle data ) const;

	[[= Method( "decrypt" )]][ [= PromiseResult {}] ] std::expected< JSValueHandle, JSException > decrypt(
		JSValueHandle algorithm,
		JSValueHandle key,
		JSValueHandle data ) const;

	[[= Method( "sign" )]][ [= PromiseResult {}] ] std::expected< JSValueHandle, JSException > sign(
		JSValueHandle algorithm,
		JSValueHandle key,
		JSValueHandle data ) const;

	[[= Method( "verify" )]][ [= PromiseResult {}] ] std::expected< JSValueHandle, JSException > verify(
		JSValueHandle algorithm,
		JSValueHandle key,
		JSValueHandle signature,
		JSValueHandle data ) const;

	[[= Method( "deriveBits" )]][ [= PromiseResult {}] ] std::expected< JSValueHandle, JSException > deriveBits(
		JSValueHandle algorithm,
		JSValueHandle key,
		std::optional< JSValueHandle > length ) const;
};

} // namespace idhan::js::crypto
