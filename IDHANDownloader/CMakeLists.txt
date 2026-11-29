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
		PUBLIC IDHANQuickJS ada::ada Jsoncpp_lib simdjson::simdjson CURL::libcurl Folly::folly_executors_cpu_thread_pool_executor
		Folly::folly_io_async_async_base Folly::folly_coro_task Folly::folly_coro_baton Folly::folly_coro_async_scope Folly::folly_coro_mutex
		Folly::folly_coro_blocking_wait Folly::folly_executors_sequenced_executor Folly::folly_io_async_scoped_event_base_thread
		PRIVATE IDHAN IDHANRuntime Folly::folly_file Folly::folly_random Folly::folly_base64 lexbor_static spdlog::spdlog OpenSSL::Crypto)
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
	add_subdirectory("${IDHAN_DEPENDENCIES}/cpp-tui" "${IDHAN_BINARY_DIR}/dependencies/cpp-tui" SYSTEM)
	AddFGLExecutable(IDHANDownloaderScriptTester ${CMAKE_CURRENT_SOURCE_DIR}/tester)
	target_compile_definitions(IDHANDownloaderScriptTester PRIVATE IDHAN_DOWNLOADER_PARSER_DIR="${IDHAN_DOWNLOADER_PARSER_DIR}")
	target_link_libraries(IDHANDownloaderScriptTester PRIVATE IDHANDownloader IDHAN IDHANRuntime
			Folly::folly_executors_serial_executor Folly::folly_coro_sleep spdlog::spdlog cpptui::cpptui)
	add_custom_target(IDHANDownloaderScriptTesterSecrets
			COMMAND ${CMAKE_COMMAND}
			"-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/secrets.json"
			"-DEXAMPLE=${CMAKE_CURRENT_SOURCE_DIR}/premade/secrets.example.json"
			"-DDESTINATION=$<TARGET_FILE_DIR:IDHANDownloaderScriptTester>/secrets.json"
			-P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/StageTesterSecrets.cmake"
			VERBATIM)
	add_dependencies(IDHANDownloaderScriptTester IDHANDownloaderAssets IDHANDownloaderScriptTesterSecrets)
endif ()

if (IDHAN_DOWNLOADER_BUILD_TESTS)
	add_subdirectory(tests)
endif ()
