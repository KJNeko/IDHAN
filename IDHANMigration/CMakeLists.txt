find_package(Python3 3.9 REQUIRED COMPONENTS Interpreter)

set(MIGRATION_SOURCE "${CMAKE_CURRENT_BINARY_DIR}/doMigration.cpp")
file(GLOB_RECURSE MIGRATION_SQLS CONFIGURE_DEPENDS
		"${CMAKE_CURRENT_SOURCE_DIR}/migrations/*")
# Docker can restore sources with older timestamps than the cached generated code.
# Track content as well as additions and removals when CMake configures the build.
set(MIGRATION_INPUT_LIST "${CMAKE_CURRENT_BINARY_DIR}/migration-inputs.txt")
set(MIGRATION_INPUTS "")
foreach (migration IN LISTS MIGRATION_SQLS)
	file(SHA256 "${migration}" checksum)
	string(APPEND MIGRATION_INPUTS "${checksum}  ${migration}\n")
endforeach ()
file(GENERATE OUTPUT "${MIGRATION_INPUT_LIST}" CONTENT "${MIGRATION_INPUTS}")

add_custom_command(
		OUTPUT "${MIGRATION_SOURCE}"
		DEPENDS ${MIGRATION_SQLS} "${MIGRATION_INPUT_LIST}" tools/generate.py
		COMMAND Python3::Interpreter "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate.py" "${MIGRATION_SOURCE}"
		COMMENT "Embedding database migrations"
		VERBATIM)

add_library(IDHANMigration STATIC ${MIGRATION_SOURCE} src/initialize.cpp src/management.cpp src/migrations.cpp)
target_include_directories(IDHANMigration PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include PRIVATE src)
target_link_libraries(IDHANMigration PUBLIC IDHANDb libpqxx::pqxx PRIVATE spdlog::spdlog)

if (BUILD_IDHAN_TESTS)
	add_test(NAME IDHANMigration.Generator COMMAND Python3::Interpreter "${CMAKE_CURRENT_SOURCE_DIR}/tests/generator.py")
endif ()
