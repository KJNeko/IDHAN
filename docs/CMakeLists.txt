find_package(Doxygen REQUIRED dot)

add_custom_target(GenerateDoxygenDocs
		COMMAND ${DOXYGEN_EXECUTABLE} ${PROJECT_SOURCE_DIR}/Doxyfile
		WORKING_DIRECTORY ${PROJECT_SOURCE_DIR}
		COMMENT "Building Doxygen docs"
		VERBATIM
)

if (TARGET IDHANServer)
	add_dependencies(IDHANServer GenerateDoxygenDocs)
endif ()
