add_library(IDHANRuntime STATIC DrainRegistry.cpp Uuid.cpp)
target_include_directories(IDHANRuntime PUBLIC ${CMAKE_CURRENT_LIST_DIR}/../include)
target_link_libraries(IDHANRuntime PUBLIC Folly::folly_coro_task PRIVATE Folly::folly_coro_baton Folly::folly_random Folly::folly_codec_uuid)

target_sources(IDHANRuntime PRIVATE io/IOUring.cpp)
target_link_libraries(IDHANRuntime PUBLIC libFGL PRIVATE spdlog::spdlog)
if (CMAKE_SYSTEM_NAME STREQUAL "Linux")
	target_sources(IDHANRuntime PRIVATE
			io/linux/IOUringLinux.cpp io/linux/OpAwaiter.cpp
			io/linux/ReadAwaiter.cpp io/linux/WriteAwaiter.cpp)
	target_link_libraries(IDHANRuntime PRIVATE uring)
endif ()
