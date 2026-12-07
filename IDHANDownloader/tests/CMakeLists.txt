file(GLOB_RECURSE IDHAN_DOWNLOADER_TEST_SOURCES CONFIGURE_DEPENDS
		"${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp")

add_executable(IDHANDownloaderTests ${IDHAN_DOWNLOADER_TEST_SOURCES})
target_link_libraries(IDHANDownloaderTests PRIVATE IDHANDownloader IDHANRuntime GTest::gtest_main GTest::gmock Folly::folly_file fgl::flags spdlog::spdlog)
target_compile_definitions(IDHANDownloaderTests PRIVATE
		IDHAN_TEST_PARSER_DIR="${IDHAN_DOWNLOADER_PARSER_DIR}"
		IDHAN_DOWNLOAD_BUFFER_BYTES=${IDHAN_DOWNLOAD_BUFFER_BYTES})
add_dependencies(IDHANDownloaderTests IDHANDownloaderAssets)

gtest_discover_tests(IDHANDownloaderTests
		TEST_PREFIX IDHANDownloader.
		DISCOVERY_MODE PRE_TEST
		PROPERTIES TIMEOUT 40)

add_executable(IDHANDownloaderFetchBenchmark EXCLUDE_FROM_ALL
		benchmarks/fetch_throughput.cpp
		src/FetchHTTPFixture.cpp)
target_include_directories(IDHANDownloaderFetchBenchmark PRIVATE src)
target_link_libraries(IDHANDownloaderFetchBenchmark PRIVATE IDHANDownloader Folly::folly_file fgl::flags)
target_compile_definitions(IDHANDownloaderFetchBenchmark PRIVATE
		IDHAN_DOWNLOAD_BUFFER_BYTES=${IDHAN_DOWNLOAD_BUFFER_BYTES})

if (BUILD_IDHAN_QUICKJS_TESTER)
	find_package(Python3 REQUIRED COMPONENTS Interpreter)
	add_test(NAME IDHANDownloader.QuickJSTester
			COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/test_quickjs_tester.py
			$<TARGET_FILE:IDHANQuickJSTester>)
	set_tests_properties(IDHANDownloader.QuickJSTester PROPERTIES TIMEOUT 40)
endif ()
