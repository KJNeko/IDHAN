cmake_minimum_required(VERSION 3.28)

if (EXISTS "${SOURCE}")
	get_filename_component(PARENT "${DESTINATION}" DIRECTORY)
	file(MAKE_DIRECTORY "${PARENT}")
	configure_file("${SOURCE}" "${DESTINATION}" COPYONLY FILE_PERMISSIONS OWNER_READ OWNER_WRITE)
elseif (EXISTS "${DESTINATION}")
	file(REMOVE "${DESTINATION}")
endif ()
