# Shared by test_package.cmake and test_fetchcontent.cmake: how to configure
# tests/package with the same compiler and libraries as FastRules itself.

function(run)
    execute_process(COMMAND ${ARGV} RESULT_VARIABLE result)
    if(NOT result EQUAL 0)
        list(JOIN ARGV " " command)
        message(FATAL_ERROR "Failed (${result}): ${command}")
    endif()
endfunction()

set(options "-DCMAKE_BUILD_TYPE=${CONFIG}")
if(PLATFORM)
    list(APPEND options -A "${PLATFORM}")
endif()
if(NOT GENERATOR MATCHES "Visual Studio|Xcode")
    list(APPEND options "-DCMAKE_CXX_COMPILER=${CXX_COMPILER}")
endif()
if(TOOLCHAIN)
    list(APPEND options "-DCMAKE_TOOLCHAIN_FILE=${TOOLCHAIN}")
endif()
if(VCPKG_DIR)
    # Use the libraries that vcpkg has already built for FastRules.
    list(APPEND options -DVCPKG_MANIFEST_MODE=OFF "-DVCPKG_INSTALLED_DIR=${VCPKG_DIR}"
        "-DVCPKG_TARGET_TRIPLET=${TRIPLET}")
    if(WIN32)
        set(ENV{PATH} "${VCPKG_DIR}/${TRIPLET}/bin;$ENV{PATH}")
    endif()
endif()
