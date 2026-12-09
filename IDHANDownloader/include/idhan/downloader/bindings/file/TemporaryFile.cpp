#include "TemporaryFile.hpp"

#include <fcntl.h>
#include <folly/Random.h>

#include <cerrno>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <system_error>

#include "idhan/io/IOUring.hpp"

namespace idhan::js
{

std::string randomFileName()
{
	const auto first { folly::Random::secureRand64() };
	const auto second { folly::Random::secureRand64() };
	return std::format( "{:016x}{:016x}", first, second );
}

static folly::coro::Task< folly::File > createNamedTemporaryFile( IOUring& io, const std::filesystem::path& directory )
{
	for ( int attempt {}; attempt < 8; ++attempt )
	{
		const auto path { directory / ( "idhan-parser-" + randomFileName() ) };
		const int descriptor { co_await io.openFile( path, O_CREAT | O_EXCL | O_RDWR | O_CLOEXEC, 0600 ) };
		if ( descriptor == -EEXIST ) continue;

		if ( descriptor < 0 )
			throw std::system_error { -descriptor, std::generic_category(), "Creating temporary parser file" };

		folly::File file { descriptor, true };
		const int removed { co_await io.removeFile( path ) };
		if ( removed == 0 || removed == -ENOENT ) co_return file;

		(void)co_await io.closeFile( static_cast< IOUring::NativeHandle >( file.release() ) );
		throw std::system_error { -removed, std::generic_category(), "Unlinking temporary parser file" };
	}

	throw std::system_error { EEXIST, std::generic_category(), "Creating temporary parser file" };
}

folly::coro::Task< folly::File > createTemporaryFile( std::filesystem::path directory )
{
	if ( directory.empty() )
	{
		const auto* configured { std::getenv( "TMPDIR" ) };
		directory = configured && *configured ? configured : "/tmp";
	}

	auto& io { IOUring::getInstance() };
	const int descriptor { co_await io.openFile( directory, O_TMPFILE | O_RDWR | O_CLOEXEC, 0600 ) };
	if ( descriptor >= 0 ) co_return folly::File { descriptor, true };

	if ( descriptor != -EOPNOTSUPP && descriptor != -EINVAL && descriptor != -EISDIR && descriptor != -ENOSYS )
		throw std::system_error { -descriptor, std::generic_category(), "Creating temporary parser file" };

	co_return co_await createNamedTemporaryFile( io, directory );
}

}
