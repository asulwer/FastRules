# Chooses the features of vcpkg.json from the options of FastRules, so that nobody has to
# name the extensions and databases twice. vcpkg reads them in project(), so this must be
# called before it. Sets VCPKG_MANIFEST_FEATURES in the caller, unless it is already set.
#
# Without vcpkg it has no effect. In a project that uses FastRules with FetchContent,
# vcpkg reads the vcpkg.json of that project instead.
function(fastrules_choose_vcpkg_features)
    if(DEFINED VCPKG_MANIFEST_FEATURES OR NOT CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
        return()
    endif()
    set(features "")
    if(FASTRULES_BUILD_TESTS)
        list(APPEND features tests)
    endif()
    if(FASTRULES_BUILD_EXTENSIONS)
        foreach(extension json xml)
            string(TOUPPER ${extension} name)
            if(NOT DEFINED FASTRULES_BUILD_${name}_EXT OR FASTRULES_BUILD_${name}_EXT)
                list(APPEND features ${extension})
            endif()
        endforeach()
        if(NOT DEFINED FASTRULES_BUILD_DB_EXT OR FASTRULES_BUILD_DB_EXT)
            if(NOT FASTRULES_DB_BACKEND)
                set(FASTRULES_DB_BACKEND sqlite3) # the default, see extensions/db/CMakeLists.txt
            endif()
            foreach(backend IN LISTS FASTRULES_DB_BACKEND)
                list(APPEND features db-${backend})
            endforeach()
            if(FASTRULES_DB_POSTGRESQL_TLS)
                list(APPEND features db-postgresql-tls)
            endif()
        endif()
    endif()
    set(VCPKG_MANIFEST_FEATURES "${features}" PARENT_SCOPE)
endfunction()
