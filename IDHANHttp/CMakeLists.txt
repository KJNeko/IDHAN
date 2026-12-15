AddFGLLibrary(IDHANHttp OBJECT ${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR}/include)

if (NOT FGL_HAS_REFLECTION)
	message(FATAL_ERROR "IDHANHttp requires C++26 reflection (for GCC, use GCC 16 or newer with -freflection)")
endif ()

target_link_libraries(
		IDHANHttp
		PUBLIC IDHAN IDHANRuntime IDHANProxygen simdjson::simdjson OpenSSL::Crypto folly Folly::folly
		PRIVATE spdlog::spdlog)

if (BUILD_IDHAN_TESTS)
	add_executable(IDHANParameterTests tests/parameter_tests.cpp)
	target_link_libraries(IDHANParameterTests PRIVATE IDHANHttp IDHAN GTest::gtest_main fgl::flags)
	gtest_discover_tests(IDHANParameterTests TEST_PREFIX IDHANHttp. DISCOVERY_MODE PRE_TEST)

	add_executable(IDHANWebSocketTests tests/websocket_frame_tests.cpp)
	target_link_libraries(IDHANWebSocketTests PRIVATE IDHANHttp GTest::gtest_main fgl::flags)
	gtest_discover_tests(IDHANWebSocketTests TEST_PREFIX IDHANHttp. DISCOVERY_MODE PRE_TEST)
endif ()
