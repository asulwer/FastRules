cmake_minimum_required(VERSION 3.28)

add_executable(fastrules_db_example db_example.cpp)
set_property(TARGET fastrules_db_example PROPERTY FOLDER "Extensions/DB/Examples")
target_link_libraries(fastrules_db_example PRIVATE fastrules-db)

# Copy SOCI and dependency DLLs to output directory (needed at runtime on Windows)
if(WIN32)
    # Determine vcpkg installed directory
    if(DEFINED VCPKG_INSTALLED_DIR)
        set(VCPKG_ROOT "${VCPKG_INSTALLED_DIR}")
    else()
        set(VCPKG_ROOT "${CMAKE_BINARY_DIR}/vcpkg_installed")
    endif()

    # Only those of the current configuration. By pattern, because the names of SOCI's
    # have its version in them.
    add_custom_command(TARGET fastrules_db_example POST_BUILD
        COMMAND ${CMAKE_COMMAND}
            -D "SRC_DIRS=${VCPKG_ROOT}/${VCPKG_TARGET_TRIPLET}/$<$<CONFIG:Debug>:debug/>bin"
            -D "DST_DIR=$<TARGET_FILE_DIR:fastrules_db_example>"
            -P "${FASTRULES_ROOT_DIR}/cmake/copy_test_dlls.cmake"
        COMMENT "Copying dependency DLLs ($<CONFIG>)"
    )

    # Copy fastrules.dll only when building the core library as a shared library
    if(FASTRULES_BUILD_SHARED)
        set(FASTRULES_DLL "$<TARGET_FILE:fastrules>")
        add_custom_command(TARGET fastrules_db_example POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${FASTRULES_DLL}"
                "$<TARGET_FILE_DIR:fastrules_db_example>/"
            COMMENT "Copying fastrules.dll"
        )
    endif()
endif()
