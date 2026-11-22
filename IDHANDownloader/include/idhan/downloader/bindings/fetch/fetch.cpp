#include "fetch.hpp"

#include "NetworkContext.hpp"

#include <folly/coro/Task.h>

#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>

#include "idhan/downloader/bindings/reflect/install.hpp"

namespace idhan::js::fetch
{

static std::expected< JSPromise, JSException > settle(
	const std::shared_ptr< IDHANJSRuntime >& runtime,
	std::expected< JSValueHandle, JSException > value_e )
{
	auto promise_e { runtime->createPromise() };

	if ( !promise_e.has_value() ) return std::unexpected { std::move( promise_e.error() ) };

	auto& [ promise, pending ] { *promise_e };
	auto settled_e {
		value_e.has_value() ? pending.resolve( std::move( *value_e ) ) : pending.reject( std::move( value_e.error() ) )
	};

	if ( !settled_e.has_value() ) return std::unexpected { std::move( settled_e.error() ) };

	return std::move( promise );
}

struct Response
{
	[[= Getter( "status" )]] std::uint16_t m_status {};
	[[= Getter( "statusText" )]] std::string m_status_text;
	[[= Getter( "url" )]] std::string m_url;
	[[= Getter( "bodyUsed" )]] bool m_body_used {};
	std::string m_body;

	explicit Response( std::string url ) : m_url( std::move( url ) ) {}

	[[= Getter( "ok" )]] bool ok() const { return m_status >= 200 && m_status < 300; }

	[[= Method( "text" )]] std::expected< JSPromise, JSException > text( const JSObject& receiver )
	{
		const auto& context { receiver.context() };
		const auto runtime { IDHANJSRuntime::fromContext( context.get() ) };

		if ( m_body_used )
		{
			return settle(
				runtime, std::unexpected { JSException::typeError( context, "Response body already used" ) } );
		}

		m_body_used = true;
		auto body { runtime->wrap( JS_NewStringLen( context.get(), m_body.data(), m_body.size() ) ) };

		if ( body.isException() ) return std::unexpected { JSException::take( context ) };

		return settle( runtime, std::move( body ) );
	}
};

[[= globalMethod( "fetch" )]] static folly::coro::Task< std::shared_ptr< Response > > fetchPage( std::string url )
{
	auto fetch_ctx { idhan::network::ctx() };
	auto response_e { co_await fetch_ctx->get( std::move( url ) ) };

	if ( !response_e.has_value() ) throw std::runtime_error { std::move( response_e.error() ) };

	auto& response { response_e.value() };
	auto result { std::make_shared< Response >( std::move( response.url ) ) };
	result->m_status = static_cast< std::uint16_t >( response.status );
	result->m_status_text = std::move( response.status_text );
	result->m_body = std::move( response.body );
	co_return result;
}

std::expected< void, JSException > installBindings( std::shared_ptr< IDHANJSRuntime > ctx )
{
	auto response_e { installClassBindings< Response >( ctx ) };

	if ( !response_e.has_value() ) return response_e;

	// auto request_e { installClassBindings< Request >( ctx ) };

	return installGlobalMethods< ^^idhan::js::fetch >( ctx );
}

} // namespace idhan::js::fetch
