cmake_minimum_required(VERSION 3.28)

add_executable(fastrules-json-tests
    test_main.cpp
    test_json_repository.cpp
    test_json_loader.cpp
    test_json_xml_roundtrip.cpp
    test_json_repository_extended.cpp
    test_strict_loading.cpp
    test_child_rules_and_versions.cpp
    test_reload_files.cpp
)
set_property(TARGET fastrules-json-tests PROPERTY FOLDER "Extensions/JSON/Tests")

# The tests load the rule files shown in docs/ and shipped as examples.
target_compile_definitions(fastrules-json-tests PRIVATE FASTRULES_SOURCE_DIR="${CMAKE_SOURCE_DIR}")

target_link_libraries(fastrules-json-tests PRIVATE
    fastrules-json
    fastrules-xml
    doctest::doctest
)

# On Windows, copy runtime DLLs next to the test executable so ctest can run it
# without relying on PATH. Only vcpkg DLLs are copied; fastrules.dll lives in
# the root output dir and is added to PATH in the add_test command below.
if(WIN32)
    # Only copy DLLs matching the current build configuration.
    set(_JSON_TEST_DLL_SRC_DIR
        "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/$<$<CONFIG:Debug>:debug/>bin"
    )

    add_custom_command(TARGET fastrules-json-tests POST_BUILD
        COMMAND ${CMAKE_COMMAND}
            -D SRC_DIRS="${_JSON_TEST_DLL_SRC_DIR}"
            -D DST_DIR="$<TARGET_FILE_DIR:fastrules-json-tests>"
            -P "${CMAKE_SOURCE_DIR}/cmake/copy_test_dlls.cmake"
        COMMENT "Copying runtime DLLs to fastrules-json-tests output directory"
    )
endif()

# Tests are registered directly with add_test.
# On Windows, prepend the root build output dir so the extension test finds
# fastrules.dll without copying it (avoids parallel-build races).
if(WIN32)
    add_test(NAME fastrules-json-tests
        COMMAND ${CMAKE_COMMAND} -E env "PATH=${CMAKE_SOURCE_DIR}/build_vs/Debug;${CMAKE_SOURCE_DIR}/build_vs/Release" $<TARGET_FILE:fastrules-json-tests>
    )
else()
    add_test(NAME fastrules-json-tests COMMAND fastrules-json-tests)
endif()
