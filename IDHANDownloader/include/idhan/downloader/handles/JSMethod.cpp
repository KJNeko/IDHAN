#include "JSMethod.hpp"

#include <stdexcept>
#include <utility>

namespace idhan::js
{

JSMethod::JSMethod( JSValueHandle receiver, JSFunc function ) :
  m_receiver( std::move( receiver ) ),
  m_function( std::move( function ) )
{}

std::expected< JSMethod, JSException > JSMethod::bind( JSValueHandle receiver, JSValueHandle function )
{
	auto function_e { JSFunc::fromValue( std::move( function ) ) };

	if ( !function_e.has_value() ) return std::unexpected { std::move( function_e.error() ) };

	if ( !receiver.context() ) return std::unexpected { JSException { "JavaScript receiver has no context" } };

	auto& callable { *function_e };

	if ( JS_GetRuntime( receiver.context().get() ) != JS_GetRuntime( callable.context().get() ) )
	{
		return std::unexpected {
			JSException::typeError( callable.context(), "JavaScript method and receiver belong to different runtimes" )
		};
	}

	return JSMethod { std::move( receiver ), std::move( callable ) };
}

const JSValueHandle& JSMethod::receiver() const noexcept
{
	return m_receiver;
}

const JSFunc& JSMethod::function() const noexcept
{
	return m_function;
}

std::expected< JSValueHandle, JSException > JSMethod::call( int argc, JSValueConst* argv ) const
{
	return m_function.callWithReceiver( m_receiver, argc, argv );
}

} // namespace idhan::js
