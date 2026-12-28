# Finds SOCI and the backends in FastRulesSOCI_FIND_COMPONENTS (sqlite3, postgresql, ...)
# and defines fastrules_soci_core and fastrules_soci_<backend> to link with. Used by the
# build of the DB extension and by the installed package.
#
# Packages such as vcpkg's come with CMake files. Ubuntu's libsoci-dev does not, so
# there the headers and libraries are looked up directly.

find_package(SOCI CONFIG QUIET)

set(_fastrules_soci_missing "")
if(NOT SOCI_FOUND)
    find_path(FASTRULES_SOCI_INCLUDE_DIR soci/soci.h)
    if(NOT FASTRULES_SOCI_INCLUDE_DIR)
        list(APPEND _fastrules_soci_missing "soci/soci.h")
    endif()
endif()

foreach(_fastrules_soci_part IN ITEMS core LISTS FastRulesSOCI_FIND_COMPONENTS)
    if(TARGET fastrules_soci_${_fastrules_soci_part})
        continue()
    endif()
    # Static builds of SOCI add a suffix to the target names.
    set(_fastrules_soci_link "")
    foreach(_fastrules_soci_target SOCI::soci_${_fastrules_soci_part} SOCI::soci_${_fastrules_soci_part}_static)
        if(NOT _fastrules_soci_link AND TARGET ${_fastrules_soci_target})
            set(_fastrules_soci_link ${_fastrules_soci_target})
        endif()
    endforeach()
    if(NOT _fastrules_soci_link AND NOT SOCI_FOUND)
        find_library(FASTRULES_SOCI_${_fastrules_soci_part}_LIBRARY soci_${_fastrules_soci_part})
        if(FASTRULES_SOCI_${_fastrules_soci_part}_LIBRARY)
            set(_fastrules_soci_link ${FASTRULES_SOCI_${_fastrules_soci_part}_LIBRARY})
        endif()
    endif()
    if(NOT _fastrules_soci_link)
        list(APPEND _fastrules_soci_missing "soci_${_fastrules_soci_part}")
        continue()
    endif()
    add_library(fastrules_soci_${_fastrules_soci_part} INTERFACE IMPORTED)
    target_link_libraries(fastrules_soci_${_fastrules_soci_part} INTERFACE ${_fastrules_soci_link})
    if(NOT SOCI_FOUND)
        target_include_directories(fastrules_soci_${_fastrules_soci_part} INTERFACE ${FASTRULES_SOCI_INCLUDE_DIR})
    endif()
endforeach()

if(_fastrules_soci_missing)
    list(JOIN _fastrules_soci_missing ", " _fastrules_soci_missing)
    set(FastRulesSOCI_FOUND FALSE)
    set(FastRulesSOCI_NOT_FOUND_MESSAGE "Not found: ${_fastrules_soci_missing}")
else()
    set(FastRulesSOCI_FOUND TRUE)
endif()
