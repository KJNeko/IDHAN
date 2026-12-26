#include "Console.hpp"

#include <spdlog/spdlog.h>

#include "idhan/downloader/IDHANJSRuntime.hpp"
#include "idhan/downloader/bindings/reflect/BindingHandle.hpp"
#include "idhan/downloader/bindings/reflect/callback.hpp"
#include "idhan/downloader/bindings/url/URL.hpp"
#include "idhan/downloader/handles/JSObject.hpp"

namespace idhan::js
{

static std::string consoleText( JSContext* ctx, JSValueConst argument )
{
	const auto value { JSValueHandle::duplicateOf( ctx, argument ) };
	const bool has_own_text {
		value.isFunction() || JS_IsError( ctx, argument ) || bindingHandle< ::URL >( argument ) != nullptr
	};

	if ( value.isObject() && !has_own_text )
	{
		const auto json_e { value.stringifyJson() };
		if ( json_e && json_e->isString() ) return json_e->toString().value_or( "<unprintable>" );
	}

	return value.toString().value_or( "<unprintable>" );
}

static JSValue consoleLog( JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int, JSValue* data )
{
	if ( !spdlog::should_log( spdlog::level::debug ) ) return JS_UNDEFINED;

	try
	{
		std::string message;
		for ( int index { 0 }; index < argc; ++index )
		{
			if ( index != 0 ) message.push_back( ' ' );

			message += consoleText( ctx, argv[ index ] );
		}

		const auto parser_name { consoleText( ctx, data[ 0 ] ) };
		spdlog::debug( "[parser][{}] {}", parser_name, message );
		return JS_UNDEFINED;
	}
	catch ( ... )
	{
		return throwNativeException( ctx, std::current_exception() );
	}
}

std::expected< void, JSException > installConsole(
	const std::shared_ptr< IDHANJSRuntime >& runtime,
	const std::string& parser_name )
{
	const auto& context { runtime->sharedContext() };
	auto name_e { JSValueHandle::fromString( context, parser_name ) };
	if ( !name_e ) return std::unexpected { std::move( name_e.error() ) };

	JSValue data { name_e->get() };
	const JSValueHandle log { context, JS_NewCFunctionData( context.get(), consoleLog, 0, 0, 1, &data ) };
	if ( log.isException() ) return std::unexpected { JSException::take( context ) };

	auto console_e { JSObject::create( context ) };
	if ( !console_e ) return std::unexpected { std::move( console_e.error() ) };

	auto log_e { console_e->defineProperty( "log", log ) };
	if ( !log_e ) return std::unexpected { std::move( log_e.error() ) };

	auto global_e { JSObject::global( context ) };
	if ( !global_e ) return std::unexpected { std::move( global_e.error() ) };

	return global_e->defineProperty( "console", *console_e );
}

} // namespace idhan::js
