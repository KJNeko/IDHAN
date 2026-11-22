#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

#include "idhan/downloader/bindings/fetch/ReadableStream.hpp"

namespace idhan
{
class FileIOUring;
}

namespace idhan::js
{

class Blob
{
	std::shared_ptr< const FileIOUring > m_file;
	std::size_t m_offset {};
	std::size_t m_length {};
	std::string m_type;

	Blob( std::shared_ptr< const FileIOUring > file, std::size_t offset, std::size_t length, std::string type );
	std::shared_ptr< fetch::ByteStreamSource > source() const;

  protected:

	Blob( FileIOUring file, std::string type );

  public:

	[[= Getter( "size" )]] std::int64_t size() const noexcept { return static_cast< std::int64_t >( m_length ); }

	[[= Getter( "type" )]] const std::string& type() const noexcept { return m_type; }

	[[= Method( "slice" )]] std::expected< std::shared_ptr< Blob >, JSException > slice(
		const JSObject& receiver,
		std::optional< JSValueHandle > start,
		std::optional< JSValueHandle > end,
		std::optional< std::string > content_type ) const;

	[[= Method( "stream" )]] std::shared_ptr< fetch::ReadableStream > stream() const;
	[[= Method( "arrayBuffer" )]] JSValueHandle arrayBuffer( const JSObject& receiver ) const;
	[[= Method( "text" )]] JSValueHandle text( const JSObject& receiver ) const;

	static std::shared_ptr< Blob > bindingReceiver( JSContext* context, JSValueConst value );
};

} // namespace idhan::js
