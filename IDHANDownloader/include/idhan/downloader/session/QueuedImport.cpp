#include "QueuedImport.hpp"

#include <string_view>
#include <utility>

#include "SessionValues.hpp"
#include "idhan/downloader/IDHANJSRuntime.hpp"

namespace idhan::downloader
{

static std::string_view stateName( const ImportState state )
{
	switch ( state )
	{
		case ImportState::completed:
			return "completed";
		case ImportState::failed:
			return "failed";
		case ImportState::skipped:
			return "skipped";
		case ImportState::canceled:
			return "canceled";
	}

	std::unreachable();
}

JSValue convertFromNative( JSContext* ctx, ImportStatus&& status )
{
	const auto context { js::IDHANJSRuntime::fromContext( ctx )->sharedContext() };
	const auto object { js::requireJS( js::JSObject::create( context ) ) };
	const bool succeeded { status.state == ImportState::completed };

	js::requireJS( object.defineProperty( "state", stringValue( context, stateName( status.state ) ) ) );
	js::requireJS( object.defineProperty( "succeeded", js::JSValueHandle { context, JS_NewBool( ctx, succeeded ) } ) );
	if ( status.error ) js::requireJS( object.defineProperty( "error", stringValue( context, *status.error ) ) );

	return object.dupValue();
}

std::shared_ptr< QueuedImport > QueuedImport::settled( ImportStatus status )
{
	auto queued { std::make_shared< QueuedImport >() };
	queued->settle( std::move( status ) );
	return queued;
}

void QueuedImport::settle( ImportStatus status )
{
	{
		const std::lock_guard lock { m_mutex };
		if ( m_status ) return;

		m_status = std::move( status );
	}

	m_settled.post();
}

folly::coro::Task< ImportStatus > QueuedImport::status()
{
	co_await m_settled;
	co_return *m_status;
}

} // namespace idhan::downloader
