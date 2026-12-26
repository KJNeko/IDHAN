#include "ImportableFile.hpp"

#include <utility>

#include "Blob.hpp"
#include "WritableStream.hpp"
#include "idhan/downloader/bindings/reflect/install.hpp"
#include "TemporaryFile.hpp"

namespace idhan::js
{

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

static folly::coro::Task< std::shared_ptr< ImportableFile > > createFile( std::shared_ptr< Blob > source )
{
	if ( source ) co_return std::make_shared< ImportableFile >( std::move( source ) );

	auto temporary { co_await createTemporaryFile() };
	auto writable { std::make_shared< WritableStream >( std::move( temporary ) ) };
	co_return std::make_shared< ImportableFile >( std::move( writable ) );
}

folly::coro::Task< std::shared_ptr< ImportableFile > > ImportableFile::create()
{
	return createFile( {} );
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

std::expected< void, JSException > ImportableFile::install(
	const std::shared_ptr< IDHANJSRuntime >& runtime,
	const JSObject& idhan_namespace )
{
	auto writable_e { installClassBindings< WritableStream >( runtime ) };
	if ( !writable_e.has_value() ) return std::unexpected { std::move( writable_e.error() ) };

	auto installed_e { installClassBindings< ImportableFile >( runtime ) };
	if ( !installed_e.has_value() ) return std::unexpected { std::move( installed_e.error() ) };

	return idhan_namespace.defineMethod( "createFile", checkedBindingCallback< createFileCallback >, 0 );
}

} // namespace idhan::js
