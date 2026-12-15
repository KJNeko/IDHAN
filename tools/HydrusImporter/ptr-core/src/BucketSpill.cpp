#include "ptr/flatten/BucketSpill.hpp"

#include <spdlog/spdlog.h>

#include <format>
#include <stdexcept>
#include <utility>

namespace idhan::hydrus::ptr
{

void BucketWriter::FileCloser::operator()( std::FILE* const file ) const noexcept
{
	if ( file != nullptr ) std::fclose( file );
}

std::filesystem::path bucketPath( const std::filesystem::path& dir, const std::size_t bucket )
{
	return dir / std::format( "{:04}.bucket", bucket );
}

std::vector< MappingEvent > readBucket( const std::filesystem::path& path )
{
	std::error_code ec;
	const auto size = std::filesystem::file_size( path, ec );
	if ( ec == std::errc::no_such_file_or_directory ) return {};
	if ( ec ) throw std::filesystem::filesystem_error( "Cannot stat bucket", path, ec );

	if ( size % sizeof( MappingEvent ) != 0 )
		throw std::runtime_error(
			std::format( "Bucket {} is {} bytes, not a whole number of events", path.string(), size ) );

	std::vector< MappingEvent > events( size / sizeof( MappingEvent ) );
	if ( events.empty() ) return events;

#ifdef _WIN32
	std::FILE* const file = ::_wfopen( path.c_str(), L"rb" );
#else
	std::FILE* const file = std::fopen( path.c_str(), "rb" );
#endif
	if ( file == nullptr ) throw std::runtime_error( std::format( "Failed to open bucket {}", path.string() ) );

	const auto read = std::fread( events.data(), sizeof( MappingEvent ), events.size(), file );
	std::fclose( file );

	if ( read != events.size() )
		throw std::runtime_error(
			std::format( "Short read on bucket {}: got {} of {} events", path.string(), read, events.size() ) );

	return events;
}

BucketWriter::BucketWriter( std::filesystem::path dir, const std::size_t buffer_events ) :
  m_dir( std::move( dir ) ),
  m_buffer_events( buffer_events == 0 ? 1 : buffer_events ),
  m_mutexes( BUCKET_COUNT )
{
	std::filesystem::create_directories( m_dir );

	m_buffers.resize( BUCKET_COUNT );
	m_counts.resize( BUCKET_COUNT );
	for ( auto& buffer : m_buffers ) buffer.reserve( m_buffer_events );
}

BucketWriter::~BucketWriter()
{
	try
	{
		flush();
	}
	catch ( const std::exception& e )
	{
		spdlog::error( "BucketWriter failed to flush during destruction: {}", e.what() );
	}
}

void BucketWriter::write( const MappingEvent& event )
{
	writeBatch( bucketFor( event.hash_id ), { &event, 1 } );
}

void BucketWriter::writeBatch( std::size_t bucket, std::span< const MappingEvent > events )
{
	std::lock_guard lock { m_mutexes.at( bucket ) };
	auto& buffer = m_buffers[ bucket ];
	m_counts[ bucket ] += events.size();
	while ( !events.empty() )
	{
		const auto count = std::min( events.size(), m_buffer_events - buffer.size() );
		buffer.append_range( events.first( count ) );
		events = events.subspan( count );
		if ( buffer.size() == m_buffer_events ) flushBucket( bucket );
	}
}

void BucketWriter::flush()
{
	for ( std::size_t bucket = 0; bucket < BUCKET_COUNT; ++bucket )
	{
		std::lock_guard< std::mutex > lock { m_mutexes[ bucket ] };
		flushBucket( bucket );
	}
}

std::uint64_t BucketWriter::written() const
{
	std::uint64_t total { 0 };
	for ( std::size_t bucket = 0; bucket < BUCKET_COUNT; ++bucket )
	{
		std::lock_guard< std::mutex > lock { m_mutexes[ bucket ] };
		total += m_counts[ bucket ];
	}
	return total;
}

void BucketWriter::flushBucket( const std::size_t bucket )
{
	auto& buffer = m_buffers[ bucket ];
	if ( buffer.empty() ) return;

	// Bound open descriptors by the number of writers, even with thousands of buckets.
	const auto path = bucketPath( m_dir, bucket );
#ifdef _WIN32
	FilePtr file { ::_wfopen( path.c_str(), L"ab" ) };
#else
	FilePtr file { std::fopen( path.c_str(), "ab" ) };
#endif
	if ( file == nullptr ) throw std::runtime_error( std::format( "Failed to open bucket {}", path.string() ) );
	const auto wrote = std::fwrite( buffer.data(), sizeof( MappingEvent ), buffer.size(), file.get() );
	if ( wrote != buffer.size() )
		throw std::runtime_error(
			std::format( "Short write on bucket {}: {} of {} events", bucket, wrote, buffer.size() ) );

	if ( std::fclose( file.release() ) != 0 ) throw std::runtime_error( "Cannot flush bucket " + path.string() );

	buffer.clear();
}

} // namespace idhan::hydrus::ptr
