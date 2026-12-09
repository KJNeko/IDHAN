#pragma once

#include <atomic>
#include <exception>
#include <memory>
#include <optional>

#include "idhan/downloader/bindings/reflect/GetSet.hpp"
#include "idhan/downloader/bindings/reflect/Method.hpp"
#include "idhan/downloader/handles/JSObject.hpp"

namespace idhan::js
{
class WritableStream;
}

namespace idhan::js::fetch
{

class ByteStreamSource;
class ReadableStreamDefaultReader;
class ReadableStreamIterator;

class ReadableStream : public std::enable_shared_from_this< ReadableStream >
{
	friend class ReadableStreamDefaultReader;
	friend class ::idhan::js::WritableStream;

	std::shared_ptr< ByteStreamSource > m_source;
	std::exception_ptr m_error {};
	bool m_used {};
	bool m_locked {};
	std::atomic_bool m_piping {};

	std::shared_ptr< ReadableStreamDefaultReader > lock( bool iterator );

  public:

	explicit ReadableStream( std::shared_ptr< ByteStreamSource > source );
	~ReadableStream();

	[[= Getter( "locked" )]] bool locked() const noexcept { return m_locked || m_piping.load(); }

	[[nodiscard]] bool used() const noexcept { return m_used; }

	[[= Method( "getReader" )]] std::expected< std::shared_ptr< ReadableStreamDefaultReader >, JSException > getReader(
		const JSObject& receiver,
		std::optional< JSValueHandle > options );
	[[= Method( "cancel" )]] JSValueHandle cancel( const JSObject& receiver );
	[[= Method( "pipeTo" )]] JSValueHandle pipeTo( const JSObject& receiver, std::shared_ptr< WritableStream > writer );
	[[= Method( WellKnownSymbol::asyncIterator )]] std::shared_ptr< ReadableStreamIterator > values();

	std::shared_ptr< ByteStreamSource > consume();
	void cancelSource();

	static std::expected< void, JSException > install( const std::shared_ptr< IDHANJSRuntime >& runtime );
};

} // namespace idhan::js::fetch
