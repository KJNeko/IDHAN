#include "FollowAwaitable.hpp"

#include <utility>

#include "FollowState.hpp"
#include "JsonBridge.hpp"
#include "idhan/downloader/bindings/promise/startPromise.hpp"
#include "idhan/downloader/handles/JSMethod.hpp"

namespace idhan::downloader
{

struct FollowResult
{
	Json::Value value;
};

static JSValue convertFromNative( JSContext* context, FollowResult&& result )
{
	return jsonToJS( js::IDHANJSRuntime::fromContext( context )->sharedContext(), result.value ).release();
}

static folly::coro::Task< FollowResult > waitForFollow( std::shared_ptr< FollowState > state )
{
	co_return FollowResult { co_await state->wait() };
}

FollowAwaitable::FollowAwaitable( std::shared_ptr< FollowState > state ) : m_state( std::move( state ) )
{}

js::JSValueHandle FollowAwaitable::then( js::JSValueHandle resolve, js::JSValueHandle reject ) const
{
	const auto& context { resolve.context() };
	auto task { waitForFollow( m_state ) };
	auto promise { js::requireJS(
		js::JSPromise::fromValue(
			js::JSValueHandle { context, js::startPromise( context.get(), std::move( task ), {} ) } ) ) };
	const auto then { js::requireJS( promise.getMethod( "then" ) ) };
	JSValueConst callbacks[] { resolve.get(), reject.get() };
	auto result { js::requireJS( then.call( 2, callbacks ) ) };
	m_state->markAwaited();
	return result;
}

} // namespace idhan::downloader
