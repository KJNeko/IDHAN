find_package(Qt6 REQUIRED COMPONENTS Core Network Concurrent Widgets)
AddFGLExecutable(DownloaderManager ${CMAKE_CURRENT_SOURCE_DIR}/src)
set_target_properties(DownloaderManager PROPERTIES AUTOMOC ON)
target_link_libraries(DownloaderManager PUBLIC Qt6::Core Qt6::Network Qt6::Widgets IDHANClient spdlog::spdlog)

if (WIN32)
	set_target_properties(DownloaderManager PROPERTIES WIN32_EXECUTABLE TRUE)
endif ()
