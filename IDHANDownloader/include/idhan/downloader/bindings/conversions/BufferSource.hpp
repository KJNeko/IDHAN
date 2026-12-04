#pragma once

#include <array>
#include <cstddef>
#include <expected>
#include <memory>
#include <optional>
#include <vector>

#include "idhan/downloader/handles/JSException.hpp"

namespace idhan::js
{

class BufferSourceIntrinsics
{
	JSClassID m_array_buffer {};
	JSClassID m_data_view {};
	std::array< JSClassID, JS_TYPED_ARRAY_FLOAT64 + 1 > m_typed_arrays {};
	JSValueHandle m_view_buffer {};
	JSValueHandle m_view_offset {};
	JSValueHandle m_view_length {};

  public:

	std::expected< void, JSException > initialize( const std::shared_ptr< JSContext >& context );
	[[nodiscard]] bool isIntegerTypedArray( const JSValueHandle& value ) const;
	std::expected< std::optional< std::vector< std::byte > >, JSException > bytes( const JSValueHandle& value ) const;
};

std::expected< std::optional< std::vector< std::byte > >, JSException > bufferSourceBytes( const JSValueHandle& value );

} // namespace idhan::js
