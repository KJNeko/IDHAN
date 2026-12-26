#include <folly/ScopeGuard.h>
#include <folly/Singleton.h>
#include <folly/coro/BlockingWait.h>
#include <folly/executors/CPUThreadPoolExecutor.h>
#include <folly/executors/SerialExecutor.h>

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <format>
#include <iostream>
#include <memory>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "FetchHTTPFixture.hpp"
#include "FetchScript.hpp"
#include "idhan/downloader/bindings/fetch/NetworkContext.hpp"
#include "idhan/downloader/bindings/installBindings.hpp"

namespace idhan::js::tests
{

static constexpr std::size_t bytes_per_kib { 1024 };
static constexpr std::size_t bytes_per_mib { 1024 * bytes_per_kib };
static constexpr std::size_t max_size_kib { 4 * 1024 * 1024 };

static std::string makePayload()
{
	std::mt19937_64 random { 0x1D4A };
	std::string block( 16 * bytes_per_mib, '\0' );
	for ( std::size_t offset {}; offset < block.size(); offset += sizeof( std::uint64_t ) )
	{
		const std::uint64_t word { random() };
		std::memcpy( block.data() + offset, &word, sizeof( word ) );
	}

	std::string bytes {};
	bytes.reserve( max_size_kib * bytes_per_kib );
	while ( bytes.size() < max_size_kib * bytes_per_kib ) bytes += block;
	return bytes;
}

static double measure(
	folly::Executor::KeepAlive<> work,
	folly::Executor::KeepAlive< folly::SequencedExecutor > js,
	const std::string_view script )
{
	auto runtime { requireJS( installBindings( std::make_shared< IDHANJSRuntime >( JSExecutors { js, work } ) ) ) };
	const auto cleanup { folly::makeGuard( [] { network::deinit(); } ) };
	(void)network::ctx();

	const auto start { std::chrono::steady_clock::now() };
	const auto result_e {
		folly::coro::blockingWait( folly::coro::co_withExecutor( js, awaitScript( runtime, script ) ) )
	};
	const auto elapsed { std::chrono::steady_clock::now() - start };
	if ( !result_e.has_value() ) throw std::runtime_error { result_e.error() };

	return std::chrono::duration< double >( elapsed ).count();
}

static void benchmark( const std::size_t iterations )
{
	folly::SingletonVault::singleton()->registrationComplete();
	const auto payload { makePayload() };
	const FetchHTTPFixture http { payload };
	folly::CPUThreadPoolExecutor pool { 2 };
	const auto work { folly::getKeepAliveToken( pool ) };
	const auto js { folly::SerialExecutor::create( work ) };

	std::cout << std::format( "Loopback fetch throughput, median of {} run(s) per size\n", iterations )
	          << "Size (KiB)  Time (ms)  Throughput (MiB/s)\n"
	          << std::flush;
	for ( std::size_t size_kib { 256 }; size_kib <= max_size_kib; size_kib *= 2 )
	{
		const auto length { size_kib * bytes_per_kib };
		const auto script { std::format(
			R"JS(
(async () => {{
    const response = await fetch("{}/throughput/{}");
    if (!response.ok) throw new Error("HTTP " + response.status);
    let received = 0;
    for await (const chunk of response.body) received += chunk.byteLength;
    if (received !== {}) throw new Error("Unexpected byte count: " + received);
}})()
)JS",
			http.origin(),
			length,
			length ) };

		std::vector< double > samples {};
		samples.reserve( iterations );
		for ( std::size_t run {}; run < iterations; ++run ) samples.push_back( measure( work, js, script ) );

		std::ranges::sort( samples );
		const auto middle { samples.size() / 2 };
		const auto median {
			samples.size() % 2 ? samples[ middle ] : ( samples[ middle - 1 ] + samples[ middle ] ) / 2
		};
		const auto throughput { static_cast< double >( length ) / bytes_per_mib / median };
		std::cout << std::format( "{:>10}  {:>9.2f}  {:>18.2f}\n", size_kib, median * 1000, throughput ) << std::flush;
	}
}

} // namespace idhan::js::tests

int main( const int argc, char** argv )
{
	std::size_t iterations { 3 };
	if ( argc == 2 )
	{
		const std::string_view count { argv[ 1 ] };
		const auto parsed { std::from_chars( count.data(), count.data() + count.size(), iterations ) };
		if ( parsed.ec != std::errc {} || parsed.ptr != count.data() + count.size() ) iterations = 0;
	}

	if ( argc > 2 || iterations == 0 )
	{
		std::cerr << "Usage: IDHANDownloaderFetchBenchmark [iterations-per-size]\n";
		return 2;
	}

	try
	{
		idhan::js::tests::benchmark( iterations );
	}
	catch ( const std::exception& error )
	{
		std::cerr << error.what() << '\n';
		return 1;
	}
}
