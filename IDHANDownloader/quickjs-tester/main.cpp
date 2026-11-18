#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "idhan/downloader/IDHANJSRuntime.hpp"
#include "idhan/downloader/JSReturn.hpp"
#include "idhan/downloader/bindings/installBindings.hpp"

namespace idhan::js::tester
{

struct PromiseRejections
{
	std::vector< std::pair< JSReturn, JSReturn > > values {};
	bool tracking_failed { false };
};

void trackRejection( JSContext* context, JSValueConst promise, JSValueConst reason, JS_BOOL handled, void* opaque ) noexcept
{
	auto& rejections { *static_cast< PromiseRejections* >( opaque ) };

	try
	{
		for ( auto it { rejections.values.begin() }; it != rejections.values.end(); ++it )
		{
			if ( JS_VALUE_GET_PTR( it->first.m_value ) == JS_VALUE_GET_PTR( promise ) )
			{
				if ( handled ) rejections.values.erase( it );

				return;
			}
		}

		if ( handled ) return;


		rejections.values.emplace_back(
			JSReturn { context, JS_DupValue( context, promise ) },
			JSReturn { context, JS_DupValue( context, reason ) } );
	}
	catch ( ... )
	{
		// QuickJS invokes this through a C callback; keep C++ exceptions inside the host.
		rejections.tracking_failed = true;
	}
}

JSValue print( JSContext* context, JSValueConst, int argc, JSValueConst* argv, int stream )
{
	auto* output { stream == 0 ? stdout : stderr };
	for ( int index { 0 }; index < argc; ++index )
	{
		std::size_t size {};
		const char* text { JS_ToCStringLen( context, &size, argv[ index ] ) };
		if ( text == nullptr ) return JS_EXCEPTION;


		if ( index != 0 ) std::fputc( ' ', output );

		std::fwrite( text, 1, size, output );
		JS_FreeCString( context, text );
	}

	std::fputc( '\n', output );
	return JS_UNDEFINED;
}

void reportError( JSContext* context, JSValueConst error )
{
	const char* message { JS_ToCString( context, error ) };
	std::fprintf( stderr, "%s\n", message ? message : "Unable to stringify JavaScript error" );
	JS_FreeCString( context, message );

	if ( !JS_IsObject( error ) ) return;


	const auto stack { JS_GetPropertyStr( context, error, "stack" ) };
	if ( JS_IsString( stack ) )
	{
		const char* text { JS_ToCString( context, stack ) };
		if ( text ) std::fprintf( stderr, "%s\n", text );

		JS_FreeCString( context, text );
	}

	JS_FreeValue( context, stack );
}

void installHost( const std::shared_ptr< IDHANJSRuntime >& runtime, int argc, char** argv )
{
	auto global { runtime->getGlobalObject() };
	auto console { runtime->newObject() };
	for ( const auto* name : { "log", "info", "debug", "warn", "error" } )
	{
		const std::string_view method { name };
		const int stream { method == "warn" || method == "error" ? 1 : 0 };
		JSReturn function {
			runtime, JS_NewCFunctionMagic( runtime->context(), print, name, 1, JS_CFUNC_generic_magic, stream )
		};
		if ( function.isException() ) throw std::runtime_error( "Failed to create console method" );

		runtime->defineProperty( console, name, function );
	}

	runtime->defineProperty( global, "console", console );
	runtime->defineProperty( global, "print", runtime->getProperty( console, "log" ) );

	auto arguments { runtime->newArray() };
	for ( int index { 0 }; index < argc; ++index )
	{
		JSReturn argument { runtime, JS_NewString( runtime->context(), argv[ index ] ) };
		if ( argument.isException() ) throw std::runtime_error( "Failed to create script argument" );

		const auto result {
			JS_SetPropertyUint32(
				runtime->context(), arguments.m_value, static_cast< std::uint32_t >( index ), argument.dupValue() )
		};
		if ( result < 0 ) throw std::runtime_error( "Failed to set script argument" );
	}

	runtime->defineProperty( global, "scriptArgs", arguments );
}

std::string readScript( const char* filename )
{
	// This CLI reads one local input before execution; no server or asynchronous I/O loop runs here.
	std::ifstream input { filename, std::ios::binary };
	if ( !input ) throw std::runtime_error( std::string { "Cannot open script: " } + filename );

	std::string source { std::istreambuf_iterator< char > { input }, std::istreambuf_iterator< char > {} };
	if ( input.bad() ) throw std::runtime_error( std::string { "Cannot read script: " } + filename );

	return source;
}

int run( const char* filename, bool module, int argc, char** argv )
{
	const auto source { readScript( filename ) };
	auto runtime { installBindings( std::make_shared< IDHANJSRuntime >() ) };
	installHost( runtime, argc, argv );

	PromiseRejections rejections;
	JS_SetHostPromiseRejectionTracker( runtime->runtime(), trackRejection, &rejections );
	auto* context { runtime->context() };
	JSReturn result {
		runtime,
		JS_Eval( context, source.c_str(), source.size(), filename, module ? JS_EVAL_TYPE_MODULE : JS_EVAL_TYPE_GLOBAL )
	};
	if ( result.isException() )
	{
		JSReturn error { runtime, JS_GetException( context ) };
		reportError( context, error.m_value );
		return EXIT_FAILURE;
	}


	while ( JS_IsJobPending( runtime->runtime() ) )
	{
		JSContext* job_context { nullptr };
		if ( JS_ExecutePendingJob( runtime->runtime(), &job_context ) < 0 )
		{
			const auto error { JS_GetException( job_context ) };
			reportError( job_context, error );
			JS_FreeValue( job_context, error );
			return EXIT_FAILURE;
		}
	}

	// Error string conversion may execute user code; freeze the rejection list before reporting it.
	JS_SetHostPromiseRejectionTracker( runtime->runtime(), nullptr, nullptr );
	for ( const auto& rejection : rejections.values )
	{
		std::fputs( "Unhandled promise rejection: ", stderr );
		reportError( context, rejection.second.m_value );
	}

	if ( rejections.tracking_failed )
	{
		std::fputs( "Failed to track promise rejections\n", stderr );
		return EXIT_FAILURE;
	}


	if ( !rejections.values.empty() ) return EXIT_FAILURE;


	if ( module && JS_PromiseState( context, result.m_value ) == JS_PROMISE_PENDING )
	{
		std::fputs( "Module is still awaiting a promise, but no jobs remain\n", stderr );
		return EXIT_FAILURE;
	}


	return EXIT_SUCCESS;
}

} // namespace idhan::js::tester

int main( int argc, char** argv )
{
	const auto usage { "Usage: IDHANQuickJSTester [--module] <script.js> [script arguments...]\n" };
	if ( argc == 2 && std::string_view { argv[ 1 ] } == "--help" )
	{
		std::fputs( usage, stdout );
		return EXIT_SUCCESS;
	}


	int index { 1 };
	bool module { false };
	if ( index < argc && std::string_view { argv[ index ] } == "--module" )
	{
		module = true;
		++index;
	}

	if ( index >= argc )
	{
		std::fputs( usage, stderr );
		return EXIT_FAILURE;
	}


	const auto* filename { argv[ index++ ] };
	module = module || std::string_view { filename }.ends_with( ".mjs" );
	try
	{
		return idhan::js::tester::run( filename, module, argc - index, argv + index );
	}
	catch ( const std::exception& error )
	{
		std::fprintf( stderr, "%s\n", error.what() );
		return EXIT_FAILURE;
	}
}
