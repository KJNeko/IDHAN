#include <folly/File.h>
#include <sys/stat.h>

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <dirent.h>
#include <fcntl.h>
#include <memory>
#include <string_view>
#include <system_error>
#include <utility>

#include "ThumbnailCache.hpp"
#include "idhan/io/IOUring.hpp"

namespace idhan::filesystem
{

constexpr std::string_view HEX_DIGITS { "0123456789abcdef" };

struct CloseThumbnailDirectory
{
	void operator()( DIR* directory ) const noexcept { ::closedir( directory ); }
};

constexpr int DIRECTORY_FLAGS { O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC };

static bool isThumbnailFilename( const std::string_view bucket, const std::string_view name )
{
	constexpr std::size_t hash_length { 64 };
	constexpr std::string_view suffix { ".webp" };
	if ( !name.ends_with( suffix ) ) return false;

	// A thumbnail is named <sha256>.<size>.webp.
	const auto stem { name.substr( 0, name.size() - suffix.size() ) };
	if ( stem.size() <= hash_length || stem[ hash_length ] != '.' ) return false;

	const auto hash { stem.substr( 0, hash_length ) };
	if ( !hash.starts_with( bucket.substr( 1 ) ) ) return false;
	if ( !std::ranges::all_of( hash, []( const char digit ) { return HEX_DIGITS.contains( digit ); } ) ) return false;

	const auto size_text { stem.substr( hash_length + 1 ) };
	if ( size_text.empty() || size_text.front() == '0' ) return false;

	unsigned size {};
	const auto end { size_text.data() + size_text.size() };
	const auto [ ptr, error ] { std::from_chars( size_text.data(), end, size ) };
	return error == std::errc {} && ptr == end && size >= 1 && size <= 4096;
}

using VisitResult = std::expected< std::size_t, std::string >;

static std::unexpected< std::string > thumbnailError( const int error, const char* operation )
{
	return std::unexpected< std::string > { std::system_error( error, std::generic_category(), operation ).what() };
}

static runtime::Task< VisitResult > removeThumbnail( const int fd, std::filesystem::path name )
{
	auto& io { IOUring::getInstance() };
	const auto status { co_await io.fileStatusAt( fd, name, AT_SYMLINK_NOFOLLOW ) };
	if ( !status )
	{
		if ( status.error() == -ENOENT ) co_return 0;
		co_return thumbnailError( -status.error(), "Checking thumbnail" );
	}
	if ( !std::filesystem::is_regular_file( *status ) ) co_return 0;

	const int result { co_await io.removeFileAt( fd, std::move( name ) ) };
	if ( result == -ENOENT ) co_return 0;
	if ( result < 0 ) co_return thumbnailError( -result, "Removing thumbnail" );
	co_return 1;
}

template < typename Visitor >
static runtime::Task< VisitResult > visitThumbnailBucket( const int root, std::string bucket, Visitor& visit )
{
	const int fd { co_await IOUring::getInstance().openFileAt( root, bucket, DIRECTORY_FLAGS, 0 ) };
	if ( fd == -ENOENT || fd == -ENOTDIR || fd == -ELOOP ) co_return 0;
	if ( fd < 0 ) co_return thumbnailError( -fd, "Opening thumbnail bucket" );

	// fdopendir takes ownership on success. closedir also closes the descriptor.
	std::unique_ptr< DIR, CloseThumbnailDirectory > directory { ::fdopendir( fd ) };
	if ( !directory )
	{
		const int error { errno };
		co_await IOUring::getInstance().closeFile( static_cast< IOUring::NativeHandle >( fd ) );
		co_return thumbnailError( error, "Opening thumbnail directory stream" );
	}

	std::size_t count {};
	while ( true )
	{
		errno = 0;
		const auto* entry { ::readdir( directory.get() ) };
		if ( !entry )
		{
			if ( errno != 0 ) co_return thumbnailError( errno, "Reading thumbnail directory" );
			co_return count;
		}

		if ( !isThumbnailFilename( bucket, entry->d_name ) ) continue;

		auto result { co_await visit( fd, entry->d_name ) };
		if ( !result ) co_return result;
		count += *result;
	}
}

template < typename Visitor >
static runtime::Task< VisitResult > visitThumbnailBuckets( const int root, Visitor& visit )
{
	std::size_t count {};
	for ( const char high : HEX_DIGITS )
	{
		for ( const char low : HEX_DIGITS )
		{
			auto result { co_await visitThumbnailBucket( root, std::string { 't', high, low }, visit ) };
			if ( !result ) co_return result;
			count += *result;
		}
	}
	co_return count;
}

template < typename Visitor >
static runtime::Task< VisitResult > visitThumbnails( std::filesystem::path path, Visitor visit )
{
	auto& io { IOUring::getInstance() };
	const int root { co_await io.openFile( std::move( path ), DIRECTORY_FLAGS, 0 ) };
	if ( root == -ENOENT ) co_return 0;
	if ( root < 0 ) co_return thumbnailError( -root, "Opening thumbnail directory" );

	folly::File directory { root, true };
	auto result { co_await visitThumbnailBuckets( directory.fd(), visit ) };
	const int closed { co_await io.closeFile( static_cast< IOUring::NativeHandle >( directory.release() ) ) };
	if ( result && closed < 0 ) co_return thumbnailError( -closed, "Closing thumbnail directory" );
	co_return result;
}

runtime::Task< VisitResult > clearThumbnailCache( std::filesystem::path path )
{
	return visitThumbnails( std::move( path ), removeThumbnail );
}

runtime::Task< std::expected< ThumbnailCacheUsage, std::string > > measureThumbnailCache( std::filesystem::path path )
{
	ThumbnailCacheUsage usage;
	auto measure = [ &usage ]( int fd, const char* name ) -> runtime::Task< VisitResult >
	{
		struct stat status {};
		if ( ::fstatat( fd, name, &status, AT_SYMLINK_NOFOLLOW ) < 0 )
		{
			if ( errno == ENOENT ) co_return 0;
			co_return thumbnailError( errno, "Measuring thumbnail" );
		}
		if ( !S_ISREG( status.st_mode ) ) co_return 0;

		usage.used_bytes += static_cast< std::uint64_t >( status.st_size );
		co_return 1;
	};

	const auto count { co_await visitThumbnails( std::move( path ), measure ) };
	if ( !count ) co_return std::unexpected( count.error() );
	usage.entries = *count;
	co_return usage;
}

} // namespace idhan::filesystem
