#pragma once

#include <expected>
#include <memory>
#include <string>

#include "SubtleCrypto.hpp"
#include "idhan/downloader/bindings/reflect/GetSet.hpp"
#include "idhan/downloader/bindings/reflect/Method.hpp"
#include "idhan/downloader/handles/JSException.hpp"

namespace idhan::js
{
class IDHANJSRuntime;
}

namespace idhan::js::crypto
{

class Crypto
{
  public:

	[[= Getter( "subtle" )]] std::shared_ptr< SubtleCrypto > m_subtle { std::make_shared< SubtleCrypto >() };

	[[= Method( "getRandomValues" )]] std::expected< JSValueHandle, JSException > getRandomValues( JSValueHandle array )
		const;

	[[= Method( "randomUUID" )]] std::string randomUUID() const;
};

std::expected< void, JSException > installCrypto( const std::shared_ptr< IDHANJSRuntime >& runtime );

} // namespace idhan::js::crypto
