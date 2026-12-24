cmake_minimum_required(VERSION 3.28)
project(fastrules-db LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(FASTRULES_DB_BACKEND "sqlite3" CACHE STRING "Database backend: postgresql, mysql, sqlite3, odbc")
set_property(CACHE FASTRULES_DB_BACKEND PROPERTY STRINGS postgresql mysql sqlite3 odbc)

set(FASTRULES_CORE_TARGET fastrules)
# Not CMAKE_SOURCE_DIR: with FetchContent, that is the project that uses FastRules.
get_filename_component(FASTRULES_ROOT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(FASTRULES_INCLUDE_DIR ${FASTRULES_ROOT_DIR}/include)

# SOCI must be available
find_package(SOCI COMPONENTS core ${FASTRULES_DB_BACKEND})
if(NOT SOCI_FOUND)
    message(WARNING "SOCI not found. DB extension will not be built. Install SOCI via vcpkg: vcpkg install soci[core,sqlite3]:x64-windows")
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
    "$<BUILD_INTERFACE:${SOCI_INCLUDE_DIRS}>"
)

# Static builds of SOCI add a suffix to the target names.
set(FASTRULES_SOCI_SUFFIX "")
if(NOT TARGET SOCI::soci_core AND TARGET SOCI::soci_core_static)
    set(FASTRULES_SOCI_SUFFIX "_static")
endif()

target_link_libraries(fastrules-db PUBLIC
    ${FASTRULES_CORE_TARGET}
    SOCI::soci_core${FASTRULES_SOCI_SUFFIX}
)

# Link sqlite3 backend directly to ensure it's available
if(TARGET SOCI::soci_sqlite3${FASTRULES_SOCI_SUFFIX})
    target_link_libraries(fastrules-db PUBLIC SOCI::soci_sqlite3${FASTRULES_SOCI_SUFFIX})
else()
    # Try to find backend library
    find_library(SOCI_SQLITE3_LIB
        NAMES soci_sqlite3_4_0 soci_sqlite3
        PATHS "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/$<$<CONFIG:Debug>:debug/>lib"
              "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/lib"
              "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/debug/lib"
    )
    if(SOCI_SQLITE3_LIB)
        target_link_libraries(fastrules-db PUBLIC "$<BUILD_INTERFACE:${SOCI_SQLITE3_LIB}>")
    endif()
endif()

# Examples
option(FASTRULES_DB_BUILD_EXAMPLES "Build DB extension examples" ON)
if(FASTRULES_DB_BUILD_EXAMPLES)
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
