#include "ReadableStream.hpp"

#include "ByteStreamSource.hpp"
#include "ReadableStreamDefaultReader.hpp"
#include "StreamPromise.hpp"

#include <stdexcept>
#include <utility>

#include "idhan/downloader/bindings/file/WritableStream.hpp"
#include "idhan/downloader/bindings/reflect/install.hpp"
#include "idhan/downloader/handles/ScopedJSAtom.hpp"

namespace idhan::js::fetch
{

class ReadableStreamIterator
{
	std::shared_ptr< ReadableStreamDefaultReader > m_reader;

  public:

	explicit ReadableStreamIterator( std::shared_ptr< ReadableStreamDefaultReader > reader ) noexcept :
	  m_reader( std::move( reader ) )
	{}

	[[= Method( "next" )]] JSValueHandle next( const JSObject& receiver ) { return m_reader->read( receiver ); }

	[[= Method( "return" )]] JSValueHandle close( const JSObject& receiver )
	{
		return m_reader->closeIterator( receiver );
	}
};

ReadableStream::ReadableStream( std::shared_ptr< ByteStreamSource > source ) : m_source( std::move( source ) )
{}

ReadableStream::~ReadableStream()
{
	if ( m_source ) m_source->cancel();
}

std::shared_ptr< ReadableStreamDefaultReader > ReadableStream::lock( const bool iterator )
{
	if ( locked() ) throw std::invalid_argument { "Stream is already locked" };

	auto reader { std::make_shared< ReadableStreamDefaultReader >( shared_from_this(), iterator ) };
	m_locked = true;
	return reader;
}

std::expected< std::shared_ptr< ReadableStreamDefaultReader >, JSException > ReadableStream::getReader(
	const JSObject& receiver,
	std::optional< JSValueHandle > options )
{
	const auto& context { receiver.context() };
	if ( options && !options->isNull() )
	{
		JSValueHandle mode { context, JS_GetPropertyStr( context.get(), options->get(), "mode" ) };
		if ( mode.isException() ) return std::unexpected { JSException::take( context ) };

		if ( !mode.isUndefined() )
		{
			JS_ThrowRangeError( context.get(), "Only default readers are supported" );
			return std::unexpected { JSException::take( context ) };
		}
	}

	return lock( false );
}

JSValueHandle ReadableStream::cancel( const JSObject& receiver )
{
	if ( locked() ) return rejectStreamPromise( receiver, "Stream is already locked" );

	cancelSource();
	const auto& context { receiver.context() };
	if ( m_error )
	{
		throwNativeException( context.get(), m_error );
		return completeStreamPromise( context, std::unexpected { JSException::take( context ) } );
	}

	return completeStreamPromise( context, JSValueHandle { context, JS_UNDEFINED } );
}

std::shared_ptr< ReadableStreamIterator > ReadableStream::values()
{
	return std::make_shared< ReadableStreamIterator >( lock( true ) );
}

JSValueHandle ReadableStream::pipeTo( const JSObject& receiver, std::shared_ptr< WritableStream > writer )
{
	if ( !writer ) return rejectStreamPromise( receiver, "Expected a WritableStream" );

	return writer->pipeFrom( receiver, *this );
}

std::shared_ptr< ByteStreamSource > ReadableStream::consume()
{
	if ( m_used || locked() ) return {};

	m_used = true;
	return std::exchange( m_source, {} );
}

void ReadableStream::cancelSource()
{
	m_used = true;
	auto source { std::exchange( m_source, {} ) };
	if ( source ) source->cancel();
}

static std::expected< ScopedJSAtom, JSException > asyncIteratorSymbol(
	const std::shared_ptr< IDHANJSRuntime >& runtime )
{
	auto global_e { JSObject::global( runtime->sharedContext() ) };
	if ( !global_e.has_value() ) return std::unexpected { std::move( global_e.error() ) };

	auto& global { *global_e };
	auto symbol_e { global.getProperty( "Symbol" ).and_then( JSObject::fromValue ) };
	if ( !symbol_e.has_value() ) return std::unexpected { std::move( symbol_e.error() ) };

	auto& symbol { *symbol_e };
	return symbol.getProperty( "asyncIterator" ).and_then( ScopedJSAtom::fromValue );
}

static JSValue iteratorSelf( JSContext* context, JSValueConst receiver, int, JSValueConst* )
{
	return JS_DupValue( context, receiver );
}

static std::expected< void, JSException > installStreamIterator(
	const std::shared_ptr< IDHANJSRuntime >& runtime,
	const JSAtom async_iterator )
{
	auto class_e { registerBindingClass< ReadableStreamIterator >( runtime, "ReadableStream Iterator" ) };
	if ( !class_e.has_value() ) return std::unexpected { std::move( class_e.error() ) };

	auto prototype_e { JSObject::create( runtime->sharedContext() ) };
	if ( !prototype_e.has_value() ) return std::unexpected { std::move( prototype_e.error() ) };

	auto& prototype { *prototype_e };
	auto methods_e { installPrototypeBindings< ReadableStreamIterator >( prototype ) };
	if ( !methods_e.has_value() ) return std::unexpected { std::move( methods_e.error() ) };

	auto self_e { JSFunc::create( runtime->sharedContext(), "[Symbol.asyncIterator]", iteratorSelf, 0 ) };
	if ( !self_e.has_value() ) return std::unexpected { std::move( self_e.error() ) };

	auto& self { *self_e };
	auto defined_e { prototype.defineProperty( async_iterator, self, JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE ) };
	if ( !defined_e.has_value() ) return std::unexpected { std::move( defined_e.error() ) };

	const auto& class_id { *class_e };
	return runtime->setClassProto( class_id, prototype );
}

std::expected< void, JSException > ReadableStream::install( const std::shared_ptr< IDHANJSRuntime >& runtime )
{
	auto reader_e { installClassBindings< ReadableStreamDefaultReader >( runtime ) };
	if ( !reader_e.has_value() ) return std::unexpected { std::move( reader_e.error() ) };

	auto stream_e { installClassBindings< ReadableStream >( runtime ) };
	if ( !stream_e.has_value() ) return std::unexpected { std::move( stream_e.error() ) };

	auto symbol_e { asyncIteratorSymbol( runtime ) };
	if ( !symbol_e.has_value() ) return std::unexpected { std::move( symbol_e.error() ) };

	const auto& symbol { *symbol_e };
	auto iterator_e { installStreamIterator( runtime, symbol.get() ) };
	if ( !iterator_e.has_value() ) return std::unexpected { std::move( iterator_e.error() ) };

	auto prototype_e { runtime->getClassProto( BindingClassID< ReadableStream >::class_id ) };
	if ( !prototype_e.has_value() ) return std::unexpected { std::move( prototype_e.error() ) };

	auto& prototype { *prototype_e };
	auto values_e {
		JSFunc::create(
			runtime->sharedContext(), "[Symbol.asyncIterator]", invokeMethod< ReadableStream, ^^ReadableStream::values >, 0 )
	};
	if ( !values_e.has_value() ) return std::unexpected { std::move( values_e.error() ) };

	const auto& values { *values_e };
	return prototype.defineProperty( symbol.get(), values, JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE );
}

} // namespace idhan::js::fetch
