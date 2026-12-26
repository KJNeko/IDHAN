#include "ptr/flatten/DefinitionStore.hpp"

#include <fcntl.h>

#include "ptr/PTRFileParser.hpp"
#ifdef _WIN32
#include <sys/stat.h>

#include <io.h>
#include <windows.h>
#include <winioctl.h>
#else
#include <sys/mman.h>

#include <unistd.h>
#endif

#include <spdlog/spdlog.h>

#include <algorithm>
#include <cstring>
#include <format>
#include <limits>
#include <stdexcept>

namespace idhan::hydrus::ptr
{

#pragma pack( push, 1 )

//! One tags.idx slot. A zero length means the id was never defined.
struct TagIndexEntry
{
	std::uint32_t offset;
	std::uint32_t length;
};

#pragma pack( pop )

static_assert( sizeof( TagIndexEntry ) == 8, "tags.idx stride is format" );

int openForWrite( const std::filesystem::path& path )
{
#ifdef _WIN32
	const int fd = ::_wopen( path.c_str(), _O_RDWR | _O_CREAT | _O_TRUNC | _O_BINARY, _S_IREAD | _S_IWRITE );
#else
	const int fd = ::open( path.c_str(), O_RDWR | O_CREAT | O_TRUNC, 0644 );
#endif
	if ( fd < 0 ) throw std::runtime_error( std::format( "Failed to open {} for writing", path.string() ) );

#ifdef _WIN32
	const auto handle = reinterpret_cast< HANDLE >( ::_get_osfhandle( fd ) );
	DWORD returned {};
	if ( !::DeviceIoControl( handle, FSCTL_SET_SPARSE, nullptr, 0, nullptr, 0, &returned, nullptr ) )
	{
		::_close( fd );
		throw std::runtime_error( std::format( "Failed to mark {} as a sparse file", path.string() ) );
	}

#endif
	return fd;
}

void closeDefinitionFile( const int fd )
{
	if ( fd < 0 ) return;

#ifdef _WIN32
	::_close( fd );
#else
	::close( fd );
#endif
}

void writeAt( const int fd, const void* const data, const std::size_t size, const std::uint64_t offset )
{
	std::size_t written { 0 };
	while ( written < size )
	{
#ifdef _WIN32
		const auto handle = reinterpret_cast< HANDLE >( ::_get_osfhandle( fd ) );
		const auto position = offset + written;
		OVERLAPPED operation {};
		operation.Offset = static_cast< DWORD >( position );
		operation.OffsetHigh = static_cast< DWORD >( position >> 32 );
		const auto count = static_cast< DWORD >( std::min< std::size_t >( size - written, MAXDWORD ) );
		DWORD result {};
		// The CRT opens a synchronous handle. Explicit offsets keep concurrent writes independent.
		if ( !::WriteFile( handle, static_cast< const std::byte* >( data ) + written, count, &result, &operation ) )
			throw std::runtime_error( "WriteFile failed while writing definitions" );

		if ( result == 0 ) throw std::runtime_error( "WriteFile wrote no definition bytes" );

#else
		const auto result = ::pwrite(
			fd,
			static_cast< const std::byte* >( data ) + written,
			size - written,
			static_cast< off_t >( offset + written ) );
		if ( result <= 0 ) throw std::runtime_error( "pwrite failed while writing definitions" );
#endif

		written += static_cast< std::size_t >( result );
	}
}

std::optional< unsigned > hexNibble( const char c )
{
	if ( c >= '0' && c <= '9' ) return static_cast< unsigned >( c - '0' );
	if ( c >= 'a' && c <= 'f' ) return static_cast< unsigned >( c - 'a' + 10 );
	if ( c >= 'A' && c <= 'F' ) return static_cast< unsigned >( c - 'A' + 10 );
	return std::nullopt;
}

std::optional< std::array< std::byte, SHA256_BYTES > > decodeSha256Hex( const std::string_view hex )
{
	if ( hex.size() != SHA256_BYTES * 2 ) return std::nullopt;

	std::array< std::byte, SHA256_BYTES > out {};
	for ( std::size_t i = 0; i < SHA256_BYTES; ++i )
	{
		const auto high = hexNibble( hex[ i * 2 ] );
		const auto low = hexNibble( hex[ i * 2 + 1 ] );
		if ( !high.has_value() || !low.has_value() ) return std::nullopt;
		out[ i ] = static_cast< std::byte >( ( *high << 4 ) | *low );
	}
	return out;
}

DefinitionWriter::DefinitionWriter( const std::filesystem::path& dir )
{
	std::filesystem::create_directories( dir );
	try
	{
		m_hashes_fd = openForWrite( dir / HASHES_FILENAME );
		m_tag_index_fd = openForWrite( dir / TAG_INDEX_FILENAME );
		m_tag_blob_fd = openForWrite( dir / TAG_BLOB_FILENAME );
	}
	catch ( ... )
	{
		closeDefinitionFile( m_hashes_fd );
		closeDefinitionFile( m_tag_index_fd );
		closeDefinitionFile( m_tag_blob_fd );
		throw;
	}
}

DefinitionWriter::~DefinitionWriter()
{
	closeDefinitionFile( m_hashes_fd );
	closeDefinitionFile( m_tag_index_fd );
	closeDefinitionFile( m_tag_blob_fd );
}

//! Coalesce consecutive IDs without filling gaps in sparse definition files.
void DefinitionWriter::writeUpdate( const DefinitionsUpdate& update )
{
	const auto sorted = []( const auto& entries )
	{
		std::vector< std::pair< std::uint32_t, std::string_view > > values;
		values.reserve( entries.size() );
		for ( const auto& [ id, text ] : entries )
		{
			if ( id < 0 ) throw std::runtime_error( "Negative PTR definition ID" );
			values.emplace_back( id, text );
		}
		std::ranges::sort( values );
		return values;
	};
	std::vector< std::array< std::byte, SHA256_BYTES > > hashes;
	std::uint64_t first {};
	const auto flush = [ & ]
	{
		if ( hashes.empty() ) return;
		writeAt( m_hashes_fd, hashes.data(), hashes.size() * SHA256_BYTES, first * SHA256_BYTES );
		hashes.clear();
	};
	for ( const auto& [ id, hex ] : sorted( update.hash_ids_to_hashes ) )
	{
		const auto decoded = decodeSha256Hex( hex );
		if ( !decoded )
		{
			++m_rejected_hashes;
			continue;
		}
		if ( id != first + hashes.size() || hashes.size() == 4096 ) flush();
		if ( hashes.empty() ) first = id;
		hashes.push_back( *decoded );
	}
	flush();

	writeTags( sorted( update.tag_ids_to_tags ) );
}

void DefinitionWriter::writeTags( std::span< const std::pair< std::uint32_t, std::string_view > > tags )
{
	std::uint64_t first {};
	std::string blob;
	for ( const auto& [ id, text ] : tags ) blob.append( text );
	if ( blob.empty() ) return;
	std::uint64_t offset;
	{
		std::lock_guard lock { m_blob_mutex };
		if ( m_blob_offset + blob.size() > std::numeric_limits< std::uint32_t >::max() )
			throw std::runtime_error( "tags.blob exceeded 4 GB" );
		offset = m_blob_offset;
		m_blob_offset += blob.size();
	}
	writeAt( m_tag_blob_fd, blob.data(), blob.size(), offset );
	std::vector< TagIndexEntry > index;
	const auto flushIndex = [ & ]
	{
		if ( index.empty() ) return;
		writeAt(
			m_tag_index_fd, index.data(), index.size() * sizeof( TagIndexEntry ), first * sizeof( TagIndexEntry ) );
		index.clear();
	};
	for ( const auto& [ id, text ] : tags )
	{
		if ( text.empty() ) continue;
		if ( id != first + index.size() ) flushIndex();
		if ( index.empty() ) first = id;
		index.push_back( { static_cast< std::uint32_t >( offset ), static_cast< std::uint32_t >( text.size() ) } );
		offset += text.size();
	}
	flushIndex();
}

bool DefinitionWriter::writeHash( const std::uint32_t hash_id, const std::string_view sha256_hex )
{
	const auto decoded = decodeSha256Hex( sha256_hex );
	if ( !decoded.has_value() )
	{
		spdlog::warn( "Rejecting malformed hash definition for hash_id={} ({} chars)", hash_id, sha256_hex.size() );
		m_rejected_hashes.fetch_add( 1, std::memory_order_relaxed );
		return false;
	}

	writeAt( m_hashes_fd, decoded->data(), SHA256_BYTES, static_cast< std::uint64_t >( hash_id ) * SHA256_BYTES );
	return true;
}

void DefinitionWriter::writeTag( const std::uint32_t tag_id, const std::string_view tag )
{
	if ( tag.empty() ) return;

	std::uint64_t offset { 0 };
	{
		std::lock_guard< std::mutex > lock { m_blob_mutex };

		if ( m_blob_offset + tag.size() > std::numeric_limits< std::uint32_t >::max() )
			throw std::runtime_error( "tags.blob exceeded 4 GB; TagIndexEntry offsets are 32-bit" );

		offset = m_blob_offset;
		m_blob_offset += tag.size();
	}

	writeAt( m_tag_blob_fd, tag.data(), tag.size(), offset );

	const TagIndexEntry entry { static_cast< std::uint32_t >( offset ), static_cast< std::uint32_t >( tag.size() ) };
	writeAt( m_tag_index_fd, &entry, sizeof( entry ), static_cast< std::uint64_t >( tag_id ) * sizeof( entry ) );
}

DefinitionReader::Mapping DefinitionReader::mapFile( const std::filesystem::path& path )
{
	std::error_code ec;
	const auto size = std::filesystem::file_size( path, ec );
	if ( ec || size == 0 ) return {};

#ifdef _WIN32
	const auto file = ::CreateFileW(
		path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr );
	if ( file == INVALID_HANDLE_VALUE )
		throw std::runtime_error( std::format( "Failed to open {} for reading", path.string() ) );

	const auto mapping = ::CreateFileMappingW( file, nullptr, PAGE_READONLY, 0, 0, nullptr );
	::CloseHandle( file );
	if ( mapping == nullptr )
		throw std::runtime_error( std::format( "Failed to create mapping for {}", path.string() ) );

	void* const data = ::MapViewOfFile( mapping, FILE_MAP_READ, 0, 0, 0 );
	::CloseHandle( mapping );
	if ( data == nullptr ) throw std::runtime_error( std::format( "Failed to map {}", path.string() ) );

#else
	const int fd = ::open( path.c_str(), O_RDONLY );
	if ( fd < 0 ) throw std::runtime_error( std::format( "Failed to open {} for reading", path.string() ) );

	void* const data = ::mmap( nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0 );
	::close( fd );

	if ( data == MAP_FAILED ) throw std::runtime_error( std::format( "Failed to mmap {}", path.string() ) );
#endif

	return Mapping { static_cast< const std::byte* >( data ), size };
}

void DefinitionReader::unmapFile( Mapping& mapping )
{
	if ( mapping.data == nullptr ) return;

#ifdef _WIN32
	::UnmapViewOfFile( mapping.data );
#else
	::munmap( const_cast< std::byte* >( mapping.data ), mapping.size );
#endif
	mapping = {};
}

DefinitionReader::DefinitionReader( const std::filesystem::path& dir ) :
  m_hashes( mapFile( dir / HASHES_FILENAME ) ),
  m_tag_index( mapFile( dir / TAG_INDEX_FILENAME ) ),
  m_tag_blob( mapFile( dir / TAG_BLOB_FILENAME ) ),
  m_defined_tags( countDefinedTags() )
{}

std::uint32_t DefinitionReader::tagIdCapacity() const noexcept
{
	const auto slots = m_tag_index.size / sizeof( TagIndexEntry );

	if ( slots > std::numeric_limits< std::uint32_t >::max() ) return std::numeric_limits< std::uint32_t >::max();
	return static_cast< std::uint32_t >( slots );
}

std::uint64_t DefinitionReader::countDefinedTags() const noexcept
{
	const auto slots = m_tag_index.size / sizeof( TagIndexEntry );

	std::uint64_t defined { 0 };
	for ( std::uint64_t slot = 0; slot < slots; ++slot )
	{
		TagIndexEntry entry {};
		std::memcpy( &entry, m_tag_index.data + slot * sizeof( TagIndexEntry ), sizeof( entry ) );
		if ( entry.length != 0 ) ++defined;
	}

	return defined;
}

DefinitionReader::~DefinitionReader()
{
	unmapFile( m_hashes );
	unmapFile( m_tag_index );
	unmapFile( m_tag_blob );
}

std::optional< std::span< const std::byte > > DefinitionReader::hash( const std::uint32_t hash_id ) const
{
	const auto offset = static_cast< std::uint64_t >( hash_id ) * SHA256_BYTES;
	if ( offset + SHA256_BYTES > m_hashes.size ) return std::nullopt;

	const std::span< const std::byte > slot { m_hashes.data + offset, SHA256_BYTES };

	for ( const auto byte : slot )
	{
		if ( byte != std::byte { 0 } ) return slot;
	}
	return std::nullopt;
}

std::optional< std::string_view > DefinitionReader::tag( const std::uint32_t tag_id ) const
{
	const auto offset = static_cast< std::uint64_t >( tag_id ) * sizeof( TagIndexEntry );
	if ( offset + sizeof( TagIndexEntry ) > m_tag_index.size ) return std::nullopt;

	TagIndexEntry entry {};
	std::memcpy( &entry, m_tag_index.data + offset, sizeof( entry ) );

	if ( entry.length == 0 ) return std::nullopt;
	if ( static_cast< std::uint64_t >( entry.offset ) + entry.length > m_tag_blob.size ) return std::nullopt;

	return std::string_view( reinterpret_cast< const char* >( m_tag_blob.data + entry.offset ), entry.length );
}

} // namespace idhan::hydrus::ptr
