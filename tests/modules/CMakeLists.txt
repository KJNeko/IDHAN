AddFGLExecutable(IDHANModuleTests ${CMAKE_CURRENT_SOURCE_DIR})
target_include_directories(IDHANModuleTests PRIVATE
		${PROJECT_SOURCE_DIR}/IDHANModules/runner-src
		${PROJECT_SOURCE_DIR}/IDHANServer/src/modules)
target_link_libraries(IDHANModuleTests PRIVATE GTest::gtest_main IDHANModuleIPC IDHANModules IDHAN)
gtest_discover_tests(IDHANModuleTests)
