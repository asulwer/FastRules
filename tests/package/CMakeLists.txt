# A program that uses an installed FastRules, as other projects would.
#   -DCOMPONENTS="json;xml"   extensions to use as well
cmake_minimum_required(VERSION 3.28)
project(fastrules_package_test LANGUAGES C CXX)

find_package(fastrules 1.0 CONFIG REQUIRED COMPONENTS ${COMPONENTS})
message(STATUS "Using FastRules ${fastrules_VERSION} from ${fastrules_DIR}")

add_executable(package_test main.cpp)
target_link_libraries(package_test PRIVATE fastrules::fastrules)
target_compile_definitions(package_test PRIVATE PACKAGE_VERSION="${fastrules_VERSION}")
foreach(component IN LISTS COMPONENTS)
    target_link_libraries(package_test PRIVATE fastrules::${component})
    string(TOUPPER ${component} name)
    target_compile_definitions(package_test PRIVATE USE_${name})
endforeach()

add_custom_target(run COMMAND package_test)
