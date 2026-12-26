include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/Dependencies.cmake")

AddFGLLibrary(
		IDHANDownloader
		STATIC
		${CMAKE_CURRENT_SOURCE_DIR}/include
		${CMAKE_CURRENT_SOURCE_DIR}/include)

target_compile_definitions(IDHANDownloader PRIVATE IDHAN_DOWNLOAD_BUFFER_BYTES=${IDHAN_DOWNLOAD_BUFFER_BYTES})
target_link_libraries(IDHANDownloader PUBLIC libFGL)

target_link_libraries(
		IDHANDownloader
		PUBLIC IDHANQuickJS ada::ada Jsoncpp_lib simdjson::simdjson CURL::libcurl Folly::folly_executors_cpu_thread_pool_executor Folly::folly_executors_global_executor
		Folly::folly_io_async_async_base Folly::folly_coro_task Folly::folly_coro_async_generator Folly::folly_coro_baton Folly::folly_coro_async_scope Folly::folly_coro_mutex
		Folly::folly_coro_blocking_wait Folly::folly_executors_sequenced_executor Folly::folly_io_async_scoped_event_base_thread
		PUBLIC IDHAN
		PRIVATE IDHANRuntime Folly::folly_file Folly::folly_file_util Folly::folly_random Folly::folly_base64 lexbor_static spdlog::spdlog OpenSSL::Crypto)
target_include_directories(IDHANDownloader SYSTEM PRIVATE ${CMAKE_SOURCE_DIR}/dependencies/ada/include)

# quickjs-libc is intentionally omitted. It provides the std/os host APIs,
# including direct filesystem and process access, which parser scripts must not have.

include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/ParserAssets.cmake)
