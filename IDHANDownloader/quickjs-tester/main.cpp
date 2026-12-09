#include <folly/Singleton.h>
#include <folly/coro/BlockingWait.h>
#include <folly/coro/Sleep.h>
#include <folly/coro/Task.h>
#include <folly/executors/CPUThreadPoolExecutor.h>
#include <folly/executors/SerialExecutor.h>
#include <spdlog/sinks/stdout_color_sinks.h>
#include <spdlog/spdlog.h>

#include <charconv>
#include <chrono>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "idhan/downloader/IDHANJSRuntime.hpp"
#include "idhan/downloader/handles/JSValueHandle.hpp"
#include "idhan/downloader/handles/JSArray.hpp"
#include "idhan/downloader/bindings/installBindings.hpp"
#include "idhan/downloader/bindings/reflect/install.hpp"

namespace idhan::js::tester::globals
{

[[= globalMethod( "sleepRandom" )]]
folly::coro::Task< std::uint32_t > sleepRandom()
{
	thread_local std::mt19937 generator { std::random_device {}() };
	std::uniform_int_distribution< std::uint32_t > distribution { 0, 10 };
	const auto seconds { distribution( generator ) };

	co_await folly::coro::sleep( std::chrono::seconds { seconds } );

	co_return seconds;
}

} // namespace idhan::js::tester::globals

namespace idhan::js::tester
{

struct ScriptOptions
{
	const char* filename;
	bool module;
	//! Calls to the module's default export after it evaluates; 0 only evaluates the script.
	unsigned runs;
	int argc;
	char** argv;
};

struct PromiseRejections
{
	std::vector< std::pair< JSValueHandle, JSValueHandle > > values {};
	bool tracking_failed { false };
};

void trackRejection( JSContext* context, JSValueConst promise, JSValueConst reason, JS_BOOL handled, void* opaque ) noexcept
{
	auto& rejections { *static_cast< PromiseRejections* >( opaque ) };

	try
	{
		for ( auto it { rejections.values.begin() }; it != rejections.values.end(); ++it )
		{
			if ( JS_VALUE_GET_PTR( it->first.get() ) == JS_VALUE_GET_PTR( promise ) )
			{
				if ( handled ) rejections.values.erase( it );

				return;
			}
		}

		if ( handled ) return;


		rejections.values.emplace_back(
			JSValueHandle { context, JS_DupValue( context, promise ) },
			JSValueHandle { context, JS_DupValue( context, reason ) } );
	}
	catch ( ... )
	{
		// QuickJS invokes this through a C callback; keep C++ exceptions inside the host.
		rejections.tracking_failed = true;
	}
}

constexpr const char* stdout_logger_name { "js-stdout" };
constexpr const char* stderr_logger_name { "js-stderr" };

void setupLogging()
{
	auto out { spdlog::stdout_color_mt( stdout_logger_name ) };
	auto err { spdlog::stderr_color_mt( stderr_logger_name ) };

	for ( const auto& logger : { out, err } )
	{
		logger->set_pattern( "[%Y-%m-%d %H:%M:%S.%e] [%^%l%$] [thread %t] %v" );
		logger->set_level( spdlog::level::trace );
		logger->flush_on( spdlog::level::trace );
	}
}

//! The function's magic value is the spdlog level; warnings and errors go to stderr.
JSValue print( JSContext* context, JSValueConst, int argc, JSValueConst* argv, int magic )
{
	const auto level { static_cast< spdlog::level::level_enum >( magic ) };
	std::string message;

	for ( int index { 0 }; index < argc; ++index )
	{
		std::size_t size {};
		const char* text { JS_ToCStringLen( context, &size, argv[ index ] ) };
		if ( text == nullptr ) return JS_EXCEPTION;

		if ( index != 0 ) message.push_back( ' ' );

		message.append( text, size );
		JS_FreeCString( context, text );
	}

	const auto logger { spdlog::get( level >= spdlog::level::warn ? stderr_logger_name : stdout_logger_name ) };
	logger->log( level, "{}", message );

	return JS_UNDEFINED;
}

void reportError( JSContext* context, JSValueConst error )
{
	const char* message { JS_ToCString( context, error ) };
	std::fprintf( stderr, "%s\n", message ? message : "Unable to stringify JavaScript error" );
	JS_FreeCString( context, message );

	if ( !JS_IsObject( error ) ) return;

	const JSValueHandle stack { context, JS_GetPropertyStr( context, error, "stack" ) };

	if ( !stack.isString() ) return;

	const char* text { JS_ToCString( context, stack.get() ) };

	if ( text ) std::fprintf( stderr, "%s\n", text );

	JS_FreeCString( context, text );
}

std::expected< void, JSException > installHost(
	const std::shared_ptr< IDHANJSRuntime >& runtime,
	int argc,
	char** argv )
{
	auto global_e { JSObject::global( runtime->sharedContext() ) };

	if ( !global_e.has_value() ) return std::unexpected { std::move( global_e.error() ) };

	auto& global { *global_e };
	auto console_e { JSObject::create( runtime->sharedContext() ) };

	if ( !console_e.has_value() ) return std::unexpected { std::move( console_e.error() ) };

	auto& console { *console_e };
	constexpr std::pair< const char*, spdlog::level::level_enum > methods[] {
		{ "log", spdlog::level::info },  { "info", spdlog::level::info }, { "debug", spdlog::level::debug },
		{ "warn", spdlog::level::warn }, { "error", spdlog::level::err },
	};

	for ( const auto& [ name, level ] : methods )
	{
		JSValueHandle function {
			runtime,
			JS_NewCFunctionMagic(
				runtime->context(), print, name, 1, JS_CFUNC_generic_magic, static_cast< int >( level ) )
		};

		if ( function.isException() ) return std::unexpected { JSException::take( runtime->sharedContext() ) };

		auto property_e { console.defineProperty( name, function ) };

		if ( !property_e.has_value() ) return std::unexpected { std::move( property_e.error() ) };
	}

	auto console_property_e { global.defineProperty( "console", console ) };

	if ( !console_property_e.has_value() ) return std::unexpected { std::move( console_property_e.error() ) };

	auto print_e { console.getProperty( "log" ).and_then(
		[ &global ]( JSValueHandle function ) { return global.defineProperty( "print", function ); } ) };

	if ( !print_e.has_value() ) return std::unexpected { std::move( print_e.error() ) };

	auto arguments_e { JSArray::create( runtime->sharedContext() ) };

	if ( !arguments_e.has_value() ) return std::unexpected { std::move( arguments_e.error() ) };

	auto& arguments { *arguments_e };

	for ( int index { 0 }; index < argc; ++index )
	{
		JSValueHandle argument { runtime, JS_NewString( runtime->context(), argv[ index ] ) };

		if ( argument.isException() ) return std::unexpected { JSException::take( runtime->sharedContext() ) };

		auto element_e { arguments.setElement( static_cast< std::uint32_t >( index ), argument ) };

		if ( !element_e.has_value() ) return std::unexpected { std::move( element_e.error() ) };
	}

	return global.defineProperty( "scriptArgs", arguments );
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

folly::coro::Task< int > startRuns(
	std::shared_ptr< IDHANJSRuntime > runtime,
	JSModuleDef* module,
	const unsigned runs )
{
	auto* context { runtime->context() };
	JSValueHandle exports { runtime, JS_GetModuleNamespace( context, module ) };

	if ( exports.isException() )
	{
		JSValueHandle error { runtime, JS_GetException( context ) };
		reportError( context, error.get() );
		co_return EXIT_FAILURE;
	}

	auto entry_e { JSObject::fromValue( std::move( exports ) )
	                   .and_then( []( JSObject module_exports ) { return module_exports.getProperty( "default" ); } )
	                   .and_then( JSFunc::fromValue ) };

	if ( !entry_e.has_value() )
	{
		std::fputs( "--runs requires the module to export a default function\n", stderr );
		co_return EXIT_FAILURE;
	}

	const auto& entry { *entry_e };
	std::vector< std::optional< JSPromise > > promises;

	for ( unsigned index { 0 }; index < runs; ++index )
	{
		JSValue argument { JS_NewInt64( context, index ) };
		auto result_e { entry.call( 1, &argument ) };

		if ( !result_e.has_value() )
		{
			reportError( context, result_e.error().value().get() );
			co_return EXIT_FAILURE;
		}

		promises.push_back( JSPromise::tryFromValue( std::move( *result_e ) ) );
	}

	runtime->drainJobs();
	co_await runtime->waitIdle();
	runtime->enter();

	int status { EXIT_SUCCESS };

	for ( std::size_t index { 0 }; index < promises.size(); ++index )
	{
		const auto& promise { promises[ index ] };

		if ( !promise ) continue;

		if ( promise->state() != JS_PROMISE_PENDING ) continue;

		std::fprintf( stderr, "Run %zu is still awaiting a promise, but no jobs remain\n", index );
		status = EXIT_FAILURE;
	}

	co_return status;
}

folly::coro::Task< int > evaluate( std::shared_ptr< IDHANJSRuntime > runtime, const ScriptOptions options )
{
	const auto source { readScript( options.filename ) };
	auto installed_e { installHost( runtime, options.argc, options.argv )
	                       .and_then( [ &runtime ] { return installGlobalMethods< ^^globals >( runtime ); } ) };

	if ( !installed_e.has_value() )
	{
		runtime->reportJobError( installed_e.error() );
		co_return EXIT_FAILURE;
	}

	auto* context { runtime->context() };
	const int flags { options.module ? JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY : JS_EVAL_TYPE_GLOBAL };
	const JSValue compiled { JS_Eval( context, source.c_str(), source.size(), options.filename, flags ) };

	if ( JS_IsException( compiled ) )
	{
		JSValueHandle error { runtime, JS_GetException( context ) };
		reportError( context, error.get() );
		co_return EXIT_FAILURE;
	}

	auto* module { options.module ? static_cast< JSModuleDef* >( JS_VALUE_GET_PTR( compiled ) ) : nullptr };
	JSValueHandle result { runtime, options.module ? JS_EvalFunction( context, compiled ) : compiled };

	if ( result.isException() )
	{
		JSValueHandle error { runtime, JS_GetException( context ) };
		reportError( context, error.get() );
		co_return EXIT_FAILURE;
	}

	runtime->drainJobs();
	co_await runtime->waitIdle();
	runtime->enter();

	auto promise { options.module ? JSPromise::tryFromValue( std::move( result ) ) : std::nullopt };

	if ( promise && promise->state() == JS_PROMISE_PENDING )
	{
		std::fputs( "Module is still awaiting a promise, but no jobs remain\n", stderr );
		co_return EXIT_FAILURE;
	}

	if ( options.runs == 0 ) co_return EXIT_SUCCESS;

	co_return co_await startRuns( runtime, module, options.runs );
}

folly::coro::Task< int > runScript( std::shared_ptr< IDHANJSRuntime > runtime, const ScriptOptions options )
{
	runtime->enter();

	PromiseRejections rejections;
	bool job_failed { false };
	JS_SetHostPromiseRejectionTracker( runtime->runtime(), trackRejection, &rejections );
	runtime->setJobErrorHandler(
		[ &job_failed ]( JSContext* context, JSValueConst error )
		{
			reportError( context, error );
			job_failed = true;
		} );

	auto evaluated { co_await folly::coro::co_awaitTry( evaluate( runtime, options ) ) };

	// Runs that never settled are cancelled here, so nothing touches the runtime after this coroutine.
	co_await runtime->shutdown();
	runtime->enter();
	runtime->setJobErrorHandler( nullptr );

	// Error string conversion may execute user code; freeze the rejection list before reporting it.
	JS_SetHostPromiseRejectionTracker( runtime->runtime(), nullptr, nullptr );

	const int status { std::move( evaluated ).value() };

	for ( const auto& rejection : rejections.values )
	{
		std::fputs( "Unhandled promise rejection: ", stderr );
		reportError( runtime->context(), rejection.second.get() );
	}

	if ( rejections.tracking_failed )
	{
		std::fputs( "Failed to track promise rejections\n", stderr );
		co_return EXIT_FAILURE;
	}

	if ( !rejections.values.empty() ) co_return EXIT_FAILURE;

	if ( job_failed ) co_return EXIT_FAILURE;

	co_return status;
}

int run( const ScriptOptions& options )
{
	folly::CPUThreadPoolExecutor pool { 4 };
	auto work { folly::getKeepAliveToken( pool ) };
	auto js { folly::SerialExecutor::create( work ) };
	auto runtime_e { installBindings( std::make_shared< IDHANJSRuntime >( JSExecutors { js, work } ) ) };

	if ( !runtime_e.has_value() )
	{
		std::fprintf( stderr, "%s\n", runtime_e.error().describe().c_str() );
		return EXIT_FAILURE;
	}

	auto& runtime { *runtime_e };

	return folly::coro::blockingWait( folly::coro::co_withExecutor( js, runScript( runtime, options ) ) );
}

std::optional< unsigned > parseRuns( const std::string_view text )
{
	unsigned runs { 0 };
	const auto [ end, error ] { std::from_chars( text.data(), text.data() + text.size(), runs ) };
	const bool parsed { error == std::errc {} && end == text.data() + text.size() };

	if ( !parsed || runs == 0 ) return std::nullopt;

	return runs;
}

} // namespace idhan::js::tester

int main( int argc, char** argv )
{
	folly::SingletonVault::singleton()->registrationComplete();
	idhan::js::tester::setupLogging();

	const auto usage { "Usage: IDHANQuickJSTester [--module] [--runs <count>] <script.js> [script arguments...]\n" };

	if ( argc == 2 && std::string_view { argv[ 1 ] } == "--help" )
	{
		std::fputs( usage, stdout );
		return EXIT_SUCCESS;
	}

	int index { 1 };
	bool module { false };
	unsigned runs { 0 };

	while ( index < argc )
	{
		const std::string_view option { argv[ index ] };

		if ( option == "--module" )
		{
			module = true;
			++index;
			continue;
		}

		if ( option != "--runs" ) break;

		const auto count { index + 1 < argc ? idhan::js::tester::parseRuns( argv[ index + 1 ] ) : std::nullopt };

		if ( !count.has_value() )
		{
			std::fputs( "--runs requires a positive count\n", stderr );
			std::fputs( usage, stderr );
			return EXIT_FAILURE;
		}

		// The runs call the module's default export, so --runs implies --module.
		runs = count.value();
		module = true;
		index += 2;
	}

	if ( index >= argc )
	{
		std::fputs( usage, stderr );
		return EXIT_FAILURE;
	}

	const auto* filename { argv[ index++ ] };
	module = module || std::string_view { filename }.ends_with( ".mjs" );

	const idhan::js::tester::ScriptOptions options {
		.filename = filename, .module = module, .runs = runs, .argc = argc - index, .argv = argv + index
	};

	try
	{
		return idhan::js::tester::run( options );
	}
	catch ( const std::exception& error )
	{
		std::fprintf( stderr, "%s\n", error.what() );
		return EXIT_FAILURE;
	}
}
