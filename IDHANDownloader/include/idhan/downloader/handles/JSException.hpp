#pragma once

#include <expected>
#include <stdexcept>
#include <type_traits>
#include <utility>

#include "JSValueHandle.hpp"

namespace idhan::js
{

class JSException
{
	JSValueHandle m_value {};
	std::string m_message;

  public:

	explicit JSException( JSValueHandle value, const char* operation = nullptr );
	explicit JSException( const char* message );
	[[nodiscard]] static JSException take(
		const std::shared_ptr< JSContext >& context,
		const char* operation = nullptr );
	[[nodiscard]] static JSException typeError( const std::shared_ptr< JSContext >& context, const char* message );
	[[nodiscard]] JSValueHandle intoValue( const std::shared_ptr< JSContext >& context ) &&;
	[[nodiscard]] JSValue raise( JSContext* context ) &&;
	[[nodiscard]] std::string describe() const;

	[[nodiscard]] const JSValueHandle& value() const noexcept { return m_value; }
};

template < typename T >
T requireJS( std::expected< T, JSException > result_e )
{
	if ( !result_e.has_value() ) throw std::runtime_error( result_e.error().describe() );

	if constexpr ( !std::is_void_v< T > ) return std::move( *result_e );
}

} // namespace idhan::js
