# API tests run independently with pytest; see api/README.md.
add_subdirectory(shared)

if (TARGET IDHANModuleIPC AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
	add_subdirectory(modules)
endif ()
