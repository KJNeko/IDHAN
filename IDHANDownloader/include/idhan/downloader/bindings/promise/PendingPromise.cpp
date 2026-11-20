#include "PendingPromise.hpp"

#include <utility>

#include "idhan/downloader/IDHANJSRuntime.hpp"

namespace idhan::js
{

PendingPromise::PendingPromise( JSReturn resolve, JSReturn reject ) noexcept :
  m_resolve( std::move( resolve ) ),
  m_reject( std::move( reject ) )
{}

std::weak_ptr< IDHANJSRuntime > PendingPromise::runtime() const
{
	return m_resolve.m_ctx;
}

void PendingPromise::settle( const JSReturn& function, JSReturn& argument )
{
	const auto owner { function.runtime() };
	JSContext* ctx { owner->context() };
	const JSReturn result { ctx, JS_Call( ctx, function.m_value, JS_UNDEFINED, 1, &argument.m_value ) };

	m_resolve = JSReturn {};
	m_reject = JSReturn {};
}

void PendingPromise::resolve( JSReturn value )
{
	settle( m_resolve, value );
}

void PendingPromise::reject( JSReturn reason )
{
	settle( m_reject, reason );
}

} // namespace idhan::js
