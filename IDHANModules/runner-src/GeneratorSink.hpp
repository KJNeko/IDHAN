#pragma once

#include <algorithm>
#include <functional>

#include "ipc/Blob.hpp"
#include "ipc/MemfdSink.hpp"

namespace idhan::runner
{

// A small file is itself the result. Once it outgrows a chunk, wait for the host to
// persist each sealed chunk before allocating the next one, including for unknown sizes.
class GeneratorSink final : public ModuleSink
{
	using Flush = std::function< std::expected< void, ModuleError >( std::size_t, int ) >;
	std::unique_ptr< ipc::MemfdSink > m_chunk;
	std::size_t m_offset {};
	const std::size_t m_limit;
	Flush m_flush;

	[[nodiscard]] std::expected< void, ModuleError > flush()
	{
		auto fd { m_chunk->seal() };
		if ( !fd ) return std::unexpected( fd.error() );
		if ( auto sent { m_flush( m_offset, fd->get() ) }; !sent ) return std::unexpected( sent.error() );
		m_offset += m_chunk->written();
		return {};
	}

  public:

	GeneratorSink( std::unique_ptr< ipc::MemfdSink > chunk, std::size_t limit, Flush callback ) :
	  m_chunk( std::move( chunk ) ),
	  m_limit( limit ),
	  m_flush( std::move( callback ) )
	{}

	[[nodiscard]] std::expected< void, ModuleError > reserve( std::size_t bytes ) override
	{
		if ( bytes > m_limit ) return std::unexpected( "Generated file exceeds the configured size limit" );
		return {};
	}

	[[nodiscard]] std::expected< void, ModuleError > write( std::span< const std::byte > bytes ) override
	{
		if ( bytes.size() > m_limit - m_offset - m_chunk->written() )
			return std::unexpected( "Generated file exceeds the configured size limit" );

		while ( !bytes.empty() )
		{
			if ( m_chunk->written() == ipc::GENERATION_CHUNK_BYTES )
			{
				if ( auto sent { flush() }; !sent ) return std::unexpected( sent.error() );
				auto next { ipc::MemfdSink::create() };
				if ( !next ) return std::unexpected( next.error() );
				m_chunk = std::move( *next );
			}
			const auto count { std::min( bytes.size(), ipc::GENERATION_CHUNK_BYTES - m_chunk->written() ) };
			if ( auto result { m_chunk->write( bytes.first( count ) ) }; !result )
				return std::unexpected( result.error() );
			bytes = bytes.subspan( count );
		}
		return {};
	}

	[[nodiscard]] std::size_t written() const { return m_offset + m_chunk->written(); }

	[[nodiscard]] std::expected< ipc::UniqueFd, ModuleError > finish()
	{
		if ( m_offset == 0 ) return m_chunk->seal();
		if ( auto sent { flush() }; !sent ) return std::unexpected( sent.error() );
		return ipc::UniqueFd {};
	}
};

} // namespace idhan::runner
