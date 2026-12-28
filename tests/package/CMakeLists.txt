# A program that uses FastRules as other projects would: an installed one, or its
# source with FetchContent.
#   -DCOMPONENTS="json;xml"          extensions to use as well
#   -DFASTRULES_SOURCE=<folder>      use FetchContent with this source
#   -DFASTRULES_VERSION=<version>    the version of that source
cmake_minimum_required(VERSION 3.28)
project(fastrules_package_test LANGUAGES C CXX)

if(FASTRULES_SOURCE)
    if(COMPONENTS)
        set(FASTRULES_BUILD_EXTENSIONS ON)
    endif()
    foreach(component json xml db)
        if(NOT component IN_LIST COMPONENTS)
            string(TOUPPER ${component} name)
            set(FASTRULES_BUILD_${name}_EXT OFF)
        endif()
    endforeach()
    include(FetchContent)
    FetchContent_Declare(fastrules SOURCE_DIR "${FASTRULES_SOURCE}")
    FetchContent_MakeAvailable(fastrules)
    set(fastrules_VERSION "${FASTRULES_VERSION}")
else()
    find_package(fastrules 1.0 CONFIG REQUIRED COMPONENTS ${COMPONENTS})
    message(STATUS "Using FastRules ${fastrules_VERSION} from ${fastrules_DIR}")
endif()

add_executable(package_test main.cpp)
target_link_libraries(package_test PRIVATE fastrules::fastrules)
target_compile_definitions(package_test PRIVATE PACKAGE_VERSION="${fastrules_VERSION}")
foreach(component IN LISTS COMPONENTS)
    target_link_libraries(package_test PRIVATE fastrules::${component})
    string(TOUPPER ${component} name)
    target_compile_definitions(package_test PRIVATE USE_${name})
endforeach()

if("sqlite3" IN_LIST FASTRULES_DB_BACKEND)
    target_compile_definitions(package_test PRIVATE DB_HAS_SQLITE=true)
else()
    target_compile_definitions(package_test PRIVATE DB_HAS_SQLITE=false)
endif()

add_custom_target(run COMMAND package_test)
