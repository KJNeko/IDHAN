include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/Dependencies.cmake")

AddFGLLibrary(
		IDHANDownloader
		STATIC
		${CMAKE_CURRENT_SOURCE_DIR}/src
		${CMAKE_CURRENT_SOURCE_DIR}/include)

file(GLOB_RECURSE IDHAN_DOWNLOADER_INCLUDE_SOURCES CONFIGURE_DEPENDS
		${CMAKE_CURRENT_SOURCE_DIR}/include/**.cpp)

target_sources(IDHANDownloader PRIVATE ${IDHAN_DOWNLOADER_INCLUDE_SOURCES})
target_link_libraries(IDHANDownloader PUBLIC libFGL)

target_link_libraries(
		IDHANDownloader
		PUBLIC IDHANQuickJS ada::ada Jsoncpp_lib simdjson::simdjson CURL::libcurl Folly::folly_executors_cpu_thread_pool_executor
		Folly::folly_io_async_async_base Folly::folly_coro_task Folly::folly_coro_baton Folly::folly_coro_async_scope Folly::folly_coro_mutex
		Folly::folly_coro_blocking_wait Folly::folly_executors_sequenced_executor Folly::folly_io_async_scoped_event_base_thread
		PRIVATE IDHAN lexbor_static spdlog::spdlog OpenSSL::Crypto)
target_include_directories(IDHANDownloader SYSTEM PRIVATE ${CMAKE_SOURCE_DIR}/dependencies/ada/include)

# quickjs-libc is intentionally omitted. It provides the std/os host APIs,
# including direct filesystem and process access, which parser scripts must not have.

include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/ParserAssets.cmake)

if (BUILD_IDHAN_QUICKJS_TESTER)
	AddFGLExecutable(IDHANQuickJSTester ${CMAKE_CURRENT_SOURCE_DIR}/quickjs-tester)
	target_link_libraries(IDHANQuickJSTester PRIVATE IDHANDownloader Folly::folly_executors_serial_executor Folly::folly_coro_sleep spdlog::spdlog)
	add_custom_target(IDHANQuickJSTesterAssets
			COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:IDHANQuickJSTester>"
			COMMAND ${CMAKE_COMMAND} -E copy_if_different
			"${CMAKE_CURRENT_SOURCE_DIR}/quickjs-tester/test.js"
			"$<TARGET_FILE_DIR:IDHANQuickJSTester>/test.js"
			VERBATIM)
	add_dependencies(IDHANQuickJSTester IDHANQuickJSTesterAssets)
endif ()

if (BUILD_IDHAN_DOWNLOADER_TESTER)
	AddFGLExecutable(IDHANDownloaderScriptTester ${CMAKE_CURRENT_SOURCE_DIR}/tester)
	target_include_directories(IDHANDownloaderScriptTester PRIVATE ${CMAKE_SOURCE_DIR}/IDHANServer/src)
	if (CMAKE_SYSTEM_NAME STREQUAL "Linux")
		target_link_libraries(IDHANDownloaderScriptTester PRIVATE uring)
	endif ()
	target_link_libraries(
			IDHANDownloaderScriptTester
			PRIVATE IDHAN IDHANRuntime IDHANDownloader OpenSSL::Crypto spdlog::spdlog CURL::libcurl Folly::folly_file)
	target_include_directories(IDHANDownloaderScriptTester SYSTEM PRIVATE ${CMAKE_SOURCE_DIR}/dependencies/ada/include)
	add_dependencies(IDHANDownloaderScriptTester IDHANDownloaderAssets)
endif ()

if (IDHAN_DOWNLOADER_BUILD_TESTS)
	add_subdirectory(tests)
endif ()
