#include "ImportableFile.hpp"

#include <fcntl.h>
#include <folly/Random.h>

#include <cerrno>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <system_error>
#include <utility>

#include "Blob.hpp"
#include "WritableStream.hpp"
#include "idhan/downloader/bindings/reflect/install.hpp"
#include "idhan/io/IOUring.hpp"

namespace idhan::js
{

static std::string randomFileName()
{
	const auto first { folly::Random::secureRand64() };
	const auto second { folly::Random::secureRand64() };
	return std::format( "{:016x}{:016x}", first, second );
}

ImportableFile::ImportableFile( std::shared_ptr< Blob > blob ) :
  m_name( randomFileName() ),
  m_blob( std::move( blob ) )
{}

ImportableFile::ImportableFile( std::shared_ptr< WritableStream > writable ) :
  m_name( randomFileName() ),
  m_writable( std::move( writable ) )
{}

std::shared_ptr< Blob > ImportableFile::finish()
{
	if ( m_writable )
	{
		m_blob = m_writable->finish();
		m_writable.reset();
	}

	return m_blob;
}

static folly::coro::Task< folly::File > createNamedTemporaryFile( IOUring& io, const std::filesystem::path& directory )
{
	for ( int attempt {}; attempt < 8; ++attempt )
	{
		const auto path { directory / ( "idhan-parser-" + randomFileName() ) };
		const int descriptor { co_await io.openFile( path, O_CREAT | O_EXCL | O_RDWR | O_CLOEXEC, 0600 ) };
		if ( descriptor == -EEXIST ) continue;

		if ( descriptor < 0 )
			throw std::system_error { -descriptor, std::generic_category(), "Creating temporary parser file" };

		folly::File file { descriptor, true };
		const int removed { co_await io.removeFile( path ) };
		if ( removed == 0 || removed == -ENOENT ) co_return file;

		(void)co_await io.closeFile( static_cast< IOUring::NativeHandle >( file.release() ) );
		throw std::system_error { -removed, std::generic_category(), "Unlinking temporary parser file" };
	}

	throw std::system_error { EEXIST, std::generic_category(), "Creating temporary parser file" };
}

static folly::coro::Task< folly::File > createTemporaryFile()
{
	const auto* configured { std::getenv( "TMPDIR" ) };
	const std::filesystem::path directory { configured && *configured ? configured : "/tmp" };
	auto& io { IOUring::getInstance() };
	const int descriptor { co_await io.openFile( directory, O_TMPFILE | O_RDWR | O_CLOEXEC, 0600 ) };
	if ( descriptor >= 0 ) co_return folly::File { descriptor, true };

	if ( descriptor != -EOPNOTSUPP && descriptor != -EINVAL && descriptor != -EISDIR && descriptor != -ENOSYS )
		throw std::system_error { -descriptor, std::generic_category(), "Creating temporary parser file" };

	co_return co_await createNamedTemporaryFile( io, directory );
}

static folly::coro::Task< std::shared_ptr< ImportableFile > > createFile( std::shared_ptr< Blob > source )
{
	if ( source ) co_return std::make_shared< ImportableFile >( std::move( source ) );

	auto temporary { co_await createTemporaryFile() };
	auto writable { std::make_shared< WritableStream >( std::move( temporary ) ) };
	co_return std::make_shared< ImportableFile >( std::move( writable ) );
}

static JSValue createFileCallback( JSContext* context, JSValueConst, int argc, JSValueConst* argv )
{
	std::shared_ptr< Blob > source {};
	if ( argc > 0 && !JS_IsUndefined( argv[ 0 ] ) )
	{
		const auto* blob { bindingHandle< Blob >( context, argv[ 0 ] ) };
		if ( !blob ) return JS_EXCEPTION;

		source = blob->m_instance;
	}

	return startPromise( context, createFile( std::move( source ) ), {} );
}

std::expected< void, JSException > ImportableFile::install( const std::shared_ptr< IDHANJSRuntime >& runtime )
{
	auto writable_e { installClassBindings< WritableStream >( runtime ) };
	if ( !writable_e.has_value() ) return std::unexpected { std::move( writable_e.error() ) };

	auto installed_e { installClassBindings< ImportableFile >( runtime ) };
	if ( !installed_e.has_value() ) return std::unexpected { std::move( installed_e.error() ) };

	auto namespace_e { JSObject::create( runtime->sharedContext() ) };
	if ( !namespace_e.has_value() ) return std::unexpected { std::move( namespace_e.error() ) };

	const auto& idhan_namespace { *namespace_e };
	auto method_e { idhan_namespace.defineMethod( "createFile", checkedBindingCallback< createFileCallback >, 0 ) };
	if ( !method_e.has_value() ) return std::unexpected { std::move( method_e.error() ) };

	auto global_e { JSObject::global( runtime->sharedContext() ) };
	if ( !global_e.has_value() ) return std::unexpected { std::move( global_e.error() ) };

	const auto& global { *global_e };
	return global.defineProperty( "idhan", idhan_namespace );
}

} // namespace idhan::js
