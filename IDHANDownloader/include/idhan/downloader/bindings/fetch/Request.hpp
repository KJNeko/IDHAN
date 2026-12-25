#pragma once

#include <expected>
#include <memory>
#include <optional>
#include <string>

#include "NetworkContext.hpp"
#include "ReadableStream.hpp"
#include "idhan/downloader/bindings/misc/Headers.hpp"
#include "idhan/downloader/bindings/reflect/GetSet.hpp"
#include "idhan/downloader/bindings/reflect/Method.hpp"
#include "idhan/downloader/session/SessionRequests.hpp"

namespace idhan::js
{
class Blob;
}

namespace idhan::js::fetch
{

struct Request
{
	[[= Getter( "url" )]] std::string m_url {};
	[[= Getter( "method" )]] std::string m_method { "GET" };
	[[= Getter( "headers" )]] std::shared_ptr< Headers > m_headers { std::make_shared< Headers >() };
	[[= Getter( "body" )]] std::shared_ptr< ReadableStream > m_body {};
	std::shared_ptr< Blob > m_content {};
	downloader::RedirectMode m_redirect { downloader::RedirectMode::follow };

	static std::expected< std::shared_ptr< Request >, JSException > create(
		const JSValueHandle& input,
		const std::optional< JSValueHandle >& init );
	std::expected< network::NetworkContext::Request, JSException > send( const std::shared_ptr< JSContext >& context );

	[[= Getter( "redirect" )]] std::string redirect() const;

	[[= Getter( "bodyUsed" )]] bool bodyUsed() const noexcept { return m_body && m_body->used(); }

	[[= Method( "clone" )]] std::expected< std::shared_ptr< Request >, JSException > clone( const JSObject& receiver )
		const;
	[[= Method( "text" )]] JSValueHandle text( const JSObject& receiver );
	[[= Method( "json" )]] JSValueHandle json( const JSObject& receiver );
	[[= Method( "arrayBuffer" )]] JSValueHandle arrayBuffer( const JSObject& receiver );
	[[= Method( "bytes" )]] JSValueHandle bytes( const JSObject& receiver );
	[[= Method( "blob" )]] JSValueHandle blob( const JSObject& receiver );

	static std::expected< void, JSException > install( const std::shared_ptr< IDHANJSRuntime >& runtime );
};

} // namespace idhan::js::fetch
