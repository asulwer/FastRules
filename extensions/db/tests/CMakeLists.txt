cmake_minimum_required(VERSION 3.28)

add_executable(fastrules-db-tests
    test_main.cpp
    test_db_repository.cpp
    test_db_repository_extended.cpp
    test_db_children_and_versions.cpp
    test_db_editing.cpp
    test_db_text.cpp
)
set_property(TARGET fastrules-db-tests PROPERTY FOLDER "Extensions/DB/Tests")

target_link_libraries(fastrules-db-tests PRIVATE
    fastrules-db
    doctest::doctest
)
if(MSVC)
    target_compile_definitions(fastrules-db-tests PRIVATE _CRT_SECURE_NO_WARNINGS) # getenv
endif()

# The same tests run with every backend. On Windows, prepend the build output dir so that
# they find fastrules.dll without copying it, which avoids races in parallel builds.
set(_environment "")
if(WIN32)
    set(_environment "PATH=path_list_prepend:$<TARGET_FILE_DIR:fastrules-db-tests>")
endif()
if("sqlite3" IN_LIST FASTRULES_DB_BACKEND)
    add_test(NAME fastrules-db-tests COMMAND ${CMAKE_COMMAND} -E env --unset=FASTRULES_TEST_POSTGRESQL
        --unset=FASTRULES_TEST_SQLSERVER $<TARGET_FILE:fastrules-db-tests>)
    set_tests_properties(fastrules-db-tests PROPERTIES ENVIRONMENT_MODIFICATION "${_environment}")
endif()
# These need a server, and are skipped without one. There are no tests for MySQL.
set(_server_postgresql postgresql)
set(_server_odbc sqlserver)
foreach(_backend postgresql odbc)
    if(_backend IN_LIST FASTRULES_DB_BACKEND)
        set(_server ${_server_${_backend}})
        # Only its own server: the variable of the other would take precedence.
        set(_other_servers POSTGRESQL SQLSERVER)
        string(TOUPPER ${_server} _name)
        list(REMOVE_ITEM _other_servers ${_name})
        list(TRANSFORM _other_servers REPLACE "(.+)" "FASTRULES_TEST_\\1=unset:")
        add_test(NAME fastrules-db-tests-${_server} COMMAND ${CMAKE_COMMAND}
            "-DTESTS=$<TARGET_FILE:fastrules-db-tests>" "-DWORK=${CMAKE_CURRENT_BINARY_DIR}/${_server}"
            -P "${FASTRULES_ROOT_DIR}/tests/cmake/test_${_server}.cmake")
        set_tests_properties(fastrules-db-tests-${_server} PROPERTIES
            ENVIRONMENT_MODIFICATION "${_environment};${_other_servers}" SKIP_REGULAR_EXPRESSION "SKIPPED")
    endif()
endforeach()

# On Windows, copy runtime dependencies next to the test executable so they are found
# without relying on PATH.
# Only vcpkg DLLs are copied here; fastrules.dll is in the root output dir and
# added to PATH in the add_test command above.
if(WIN32)
    set(DB_TESTS_DIR "$<TARGET_FILE_DIR:fastrules-db-tests>")
    # Copy only DLLs matching the current build configuration to avoid mixing
    # Debug and Release runtimes (which can break SQLite/SOCI at runtime).
    set(_DB_TEST_DLL_SRC_DIRS
        "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/$<$<CONFIG:Debug>:debug/>bin"
    )
    string(JOIN "|" _DB_TEST_DLL_SRC_DIRS_STR ${_DB_TEST_DLL_SRC_DIRS})

    add_custom_command(TARGET fastrules-db-tests POST_BUILD
        COMMAND ${CMAKE_COMMAND}
            -D SRC_DIRS="${_DB_TEST_DLL_SRC_DIRS_STR}"
            -D DST_DIR="${DB_TESTS_DIR}"
            -P "${FASTRULES_ROOT_DIR}/cmake/copy_test_dlls.cmake"
        COMMENT "Copying runtime DLLs to fastrules-db-tests output directory"
    )
endif()
