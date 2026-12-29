cmake_minimum_required(VERSION 3.28)
project(fastrules-db LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# One or more, for example "sqlite3;postgresql"
set(FASTRULES_DB_BACKEND "sqlite3" CACHE STRING "Database backends: postgresql, mysql, sqlite3")
foreach(_backend IN LISTS FASTRULES_DB_BACKEND)
    if(NOT _backend MATCHES "^(postgresql|mysql|sqlite3)$")
        message(FATAL_ERROR "FASTRULES_DB_BACKEND: unknown backend '${_backend}'. Use postgresql, mysql or sqlite3.")
    endif()
endforeach()

set(FASTRULES_CORE_TARGET fastrules)
# Not CMAKE_SOURCE_DIR: with FetchContent, that is the project that uses FastRules.
get_filename_component(FASTRULES_ROOT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(FASTRULES_INCLUDE_DIR ${FASTRULES_ROOT_DIR}/include)

# SOCI must be available
list(APPEND CMAKE_MODULE_PATH "${FASTRULES_ROOT_DIR}/cmake")
find_package(FastRulesSOCI COMPONENTS ${FASTRULES_DB_BACKEND})
if(NOT FastRulesSOCI_FOUND)
    message(WARNING "The DB extension will not be built. ${FastRulesSOCI_NOT_FOUND_MESSAGE}. "
        "Install SOCI with the vcpkg features db (SQLite) or postgresql, or with libsoci-dev on Ubuntu.")
    return()
endif()

add_library(fastrules-db STATIC
    src/db_repository.cpp
    include/fastrules/db_bool.hpp
    include/fastrules/db_repository.hpp
)
add_library(fastrules::db ALIAS fastrules-db)
set_property(TARGET fastrules-db PROPERTY FOLDER "Extensions/DB")

# Organize headers in VS
source_group("Header Files" FILES
    include/fastrules/db_bool.hpp
    include/fastrules/db_repository.hpp
)

target_include_directories(fastrules-db PUBLIC
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
    "$<BUILD_INTERFACE:${FASTRULES_INCLUDE_DIR}>"
    "$<BUILD_INTERFACE:${FASTRULES_ROOT_DIR}/extensions/include>"
)

target_link_libraries(fastrules-db PUBLIC ${FASTRULES_CORE_TARGET} fastrules_soci_core)

# Linked directly, because SOCI often cannot find the backends itself at run time.
foreach(_backend IN LISTS FASTRULES_DB_BACKEND)
    target_link_libraries(fastrules-db PUBLIC fastrules_soci_${_backend})
    string(TOUPPER ${_backend} _name)
    target_compile_definitions(fastrules-db PRIVATE FASTRULES_DB_${_name})
endforeach()

# SOCI's header for PostgreSQL includes the one of PostgreSQL itself.
if("postgresql" IN_LIST FASTRULES_DB_BACKEND)
    find_package(PostgreSQL REQUIRED)
    target_include_directories(fastrules-db PRIVATE ${PostgreSQL_INCLUDE_DIRS})
endif()

# Examples
option(FASTRULES_DB_BUILD_EXAMPLES "Build DB extension examples" ON)
# The example uses SQLite.
if(FASTRULES_DB_BUILD_EXAMPLES AND "sqlite3" IN_LIST FASTRULES_DB_BACKEND)
    add_subdirectory(examples)
endif()

# Tests
# Default to the core project's setting rather than ON - see the note in
# extensions/json/CMakeLists.txt. Extension tests require doctest, which a
# consumer build with FASTRULES_BUILD_TESTS=OFF does not provide.
if(NOT DEFINED FASTRULES_BUILD_TESTS)
    set(FASTRULES_BUILD_TESTS OFF)
endif()
option(FASTRULES_DB_BUILD_TESTS "Build DB extension tests" ${FASTRULES_BUILD_TESTS})
if(FASTRULES_DB_BUILD_TESTS AND NOT FASTRULES_IN_TREE_TESTS)
    enable_testing()
    add_subdirectory(tests)
elseif(FASTRULES_DB_BUILD_TESTS AND FASTRULES_IN_TREE_TESTS)
    add_subdirectory(tests)
endif()

# Install
include(GNUInstallDirs)
set_target_properties(fastrules-db PROPERTIES EXPORT_NAME db)
install(TARGETS fastrules-db
    EXPORT fastrules-db-targets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)
install(EXPORT fastrules-db-targets
    NAMESPACE fastrules::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/fastrules
)
install(DIRECTORY include/fastrules
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)
install(FILES ${FASTRULES_ROOT_DIR}/cmake/FindFastRulesSOCI.cmake
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/fastrules
)
