#pragma once

#include <exception>
#include <memory>
#include <optional>

#include "idhan/downloader/bindings/reflect/GetSet.hpp"
#include "idhan/downloader/bindings/reflect/Method.hpp"
#include "idhan/downloader/handles/JSObject.hpp"

namespace idhan::network
{
class ResponseBody;
}

namespace idhan::js::fetch
{

class ReadableStreamDefaultReader;
class ReadableStreamIterator;

class ReadableStream : public std::enable_shared_from_this< ReadableStream >
{
	friend class ReadableStreamDefaultReader;

	std::shared_ptr< network::ResponseBody > m_source;
	std::exception_ptr m_error {};
	bool m_used {};
	bool m_locked {};

	std::shared_ptr< ReadableStreamDefaultReader > lock( bool iterator );

  public:

	explicit ReadableStream( std::shared_ptr< network::ResponseBody > source );
	~ReadableStream();

	[[= Getter( "locked" )]] bool locked() const noexcept { return m_locked; }

	[[nodiscard]] bool used() const noexcept { return m_used; }

	[[= Method( "getReader" )]] std::expected< std::shared_ptr< ReadableStreamDefaultReader >, JSException > getReader(
		const JSObject& receiver,
		std::optional< JSValueHandle > options );
	[[= Method( "cancel" )]] JSValueHandle cancel( const JSObject& receiver );
	std::shared_ptr< ReadableStreamIterator > values();

	std::shared_ptr< network::ResponseBody > consume();
	void cancelSource();

	static std::expected< void, JSException > install( const std::shared_ptr< IDHANJSRuntime >& runtime );
};

} // namespace idhan::js::fetch
