cmake_minimum_required(VERSION 3.28)
project(fastrules-xml LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# pugixml is provided by vcpkg
find_package(pugixml CONFIG REQUIRED)

set(FASTRULES_CORE_TARGET fastrules)
# Not CMAKE_SOURCE_DIR: with FetchContent, that is the project that uses FastRules.
get_filename_component(FASTRULES_ROOT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(FASTRULES_INCLUDE_DIR ${FASTRULES_ROOT_DIR}/include)

add_library(fastrules-xml STATIC
    src/xml_repository.cpp
    src/xml_loader.cpp
    src/xml_serialization.cpp
    include/fastrules/xml_loader.hpp
    include/fastrules/xml_repository.hpp
    include/fastrules/xml_serialization.hpp
)
add_library(fastrules::xml ALIAS fastrules-xml)
set_property(TARGET fastrules-xml PROPERTY FOLDER "Extensions/XML")

# Organize headers in VS
source_group("Header Files" FILES
    include/fastrules/xml_loader.hpp
    include/fastrules/xml_repository.hpp
    include/fastrules/xml_serialization.hpp
)

target_include_directories(fastrules-xml PUBLIC
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
    "$<BUILD_INTERFACE:${FASTRULES_INCLUDE_DIR}>"
    "$<BUILD_INTERFACE:${FASTRULES_ROOT_DIR}/extensions/include>"
)

target_link_libraries(fastrules-xml PUBLIC
    ${FASTRULES_CORE_TARGET}
    pugixml::pugixml
)

# Examples
option(FASTRULES_XML_BUILD_EXAMPLES "Build XML extension examples" ON)
if(FASTRULES_XML_BUILD_EXAMPLES)
    add_subdirectory(examples)
endif()

# Tests
# Default to the core project's setting rather than ON - see the note in
# extensions/json/CMakeLists.txt. Extension tests require doctest, which a
# consumer build with FASTRULES_BUILD_TESTS=OFF does not provide.
if(NOT DEFINED FASTRULES_BUILD_TESTS)
    set(FASTRULES_BUILD_TESTS OFF)
endif()
option(FASTRULES_XML_BUILD_TESTS "Build XML extension tests" ${FASTRULES_BUILD_TESTS})
if(FASTRULES_XML_BUILD_TESTS AND NOT FASTRULES_IN_TREE_TESTS)
    enable_testing()
    add_subdirectory(tests)
elseif(FASTRULES_XML_BUILD_TESTS AND FASTRULES_IN_TREE_TESTS)
    add_subdirectory(tests)
endif()

# Install
include(GNUInstallDirs)
set_target_properties(fastrules-xml PROPERTIES EXPORT_NAME xml)
install(TARGETS fastrules-xml
    EXPORT fastrules-xml-targets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)
install(EXPORT fastrules-xml-targets
    NAMESPACE fastrules::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/fastrules
)
install(DIRECTORY include/fastrules
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)
