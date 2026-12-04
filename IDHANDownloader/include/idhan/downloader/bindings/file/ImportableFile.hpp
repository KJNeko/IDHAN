#pragma once

#include <folly/coro/Task.h>

#include <memory>
#include <string>

#include "idhan/downloader/bindings/reflect/GetSet.hpp"
#include "idhan/downloader/bindings/reflect/Method.hpp"
#include "idhan/downloader/handles/JSException.hpp"

namespace idhan::js
{

class Blob;
class JSObject;
class WritableStream;

class ImportableFile final
{
	std::string m_name;
	std::shared_ptr< Blob > m_blob {};
	std::shared_ptr< WritableStream > m_writable {};

  public:

	explicit ImportableFile( std::shared_ptr< Blob > blob );
	explicit ImportableFile( std::shared_ptr< WritableStream > writable );

	[[= Getter( "name" )]] const std::string& name() const noexcept { return m_name; }

	[[= Getter( "writable" )]] const std::shared_ptr< WritableStream >& writable() const noexcept { return m_writable; }

	[[= Method( "finish" )]] std::shared_ptr< Blob > finish();

	static folly::coro::Task< std::shared_ptr< ImportableFile > > create();

	static std::expected< void, JSException > install(
		const std::shared_ptr< IDHANJSRuntime >& runtime,
		const JSObject& idhan_namespace );
};

} // namespace idhan::js
