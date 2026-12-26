#include "PendingPromise.hpp"

#include <stdexcept>
#include <utility>

#include "idhan/downloader/IDHANJSRuntime.hpp"

namespace idhan::js
{

PendingPromise::PendingPromise( JSFunc resolve, JSFunc reject ) :
  m_resolve( std::move( resolve ) ),
  m_reject( std::move( reject ) )
{}

std::expected< PendingPromise, JSException > PendingPromise::create( JSValueHandle resolve, JSValueHandle reject )
{
	auto resolve_e { JSFunc::fromValue( std::move( resolve ) ) };

	if ( !resolve_e.has_value() ) return std::unexpected { std::move( resolve_e.error() ) };

	auto reject_e { JSFunc::fromValue( std::move( reject ) ) };

	if ( !reject_e.has_value() ) return std::unexpected { std::move( reject_e.error() ) };

	return PendingPromise { std::move( *resolve_e ), std::move( *reject_e ) };
}

std::weak_ptr< IDHANJSRuntime > PendingPromise::runtime() const
{
	if ( !m_resolve ) return {};

	auto* owner { static_cast< IDHANJSRuntime* >( JS_GetContextOpaque( m_resolve->context().get() ) ) };

	if ( owner == nullptr ) return {};

	return owner->weak_from_this();
}

std::expected< void, JSException > PendingPromise::settle( const JSFunc& function, const JSValueHandle& argument )
{
	if ( !argument.context() )
	{
		return std::unexpected { JSException { "Promise settlement value has no context" } };
	}

	if ( JS_GetRuntime( argument.context().get() ) != JS_GetRuntime( function.context().get() ) )
	{
		return std::unexpected { JSException { "Promise settlement value belongs to another runtime" } };
	}

	JSValueConst arguments[] { argument.get() };
	auto result_e { function.call( 1, arguments ) };
	m_resolve.reset();
	m_reject.reset();

	if ( !result_e.has_value() ) return std::unexpected { std::move( result_e.error() ) };

	return {};
}

std::expected< void, JSException > PendingPromise::resolve( JSValueHandle value )
{
	if ( !m_resolve ) return std::unexpected { JSException { "JavaScript promise has already settled" } };

	return settle( *m_resolve, value );
}

std::expected< void, JSException > PendingPromise::reject( JSException reason )
{
	if ( !m_reject ) return std::unexpected { JSException { "JavaScript promise has already settled" } };

	auto value { std::move( reason ).intoValue( m_reject->context() ) };
	return settle( *m_reject, value );
}

} // namespace idhan::js
