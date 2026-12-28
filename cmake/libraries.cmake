# SPDX-License-Identifier: MIT
#
# The libraries under lib/, static only.
#
# Each group of tests/lib-groups.txt but "app" is a library lib/libfyNAME, and
# the file names the libraries that it may use. fyai links fyai_fyNAME, and the
# tests of a library link fyai_libNAME, which also reaches its internals.
#
# By default the two names are one plain static library. With
# FYAI_HIDE_LIB_SYMBOLS, fyai_fyNAME is one object in which each symbol that no
# FY_EXPORT marks is local. A visibility has no effect in a plain static
# library: a hidden symbol still links. The partial link and the localisation
# make it hold. The hidden names then leave the dynamic symbol table of fyai,
# and a backtrace does not show them.

option(FYAI_HIDE_LIB_SYMBOLS
    "Make the symbols that a library does not export local to it" OFF)

# Set NAMES_VAR to the names of the libraries.
function(fyai_library_names NAMES_VAR)
    set(_groups_file "${CMAKE_CURRENT_SOURCE_DIR}/tests/lib-groups.txt")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        "${_groups_file}")
    file(STRINGS "${_groups_file}" _lines REGEX "^group ")
    set(_names "")
    foreach(_line ${_lines})
        string(REGEX MATCHALL "[a-z]+" _words "${_line}")
        list(POP_FRONT _words _keyword _name)
        if(NOT _name STREQUAL "app")
            list(APPEND _names ${_name})
            set(FYAI_LIB_USES_${_name} ${_words} PARENT_SCOPE)
        endif()
    endforeach()
    set(${NAMES_VAR} "${_names}" PARENT_SCOPE)
endfunction()

function(fyai_add_libraries)
    fyai_library_names(_names)

    foreach(_name ${_names})
        set(_sources ${FYAI_SOURCES})
        list(FILTER _sources INCLUDE REGEX "^lib/libfy${_name}/")
        set(_lib fyai_lib${_name})
        add_library(${_lib} STATIC ${_sources})
        target_compile_options(${_lib}
            PUBLIC ${FYAI_C_DIALECT} ${FYAI_C_WARNINGS} ${ASAN_C_FLAGS})
        if(FYAI_HIDE_LIB_SYMBOLS)
            target_compile_options(${_lib} PRIVATE -fvisibility=hidden)
        endif()
        target_compile_definitions(${_lib}
            PUBLIC _GNU_SOURCE HAVE_CONFIG_H VERSION="${PROJECT_VERSION}"
            PRIVATE $<$<NOT:$<CONFIG:DEBUG>>:NDEBUG>)
        target_include_directories(${_lib} PUBLIC
            ${CMAKE_CURRENT_SOURCE_DIR}/lib/libfy${_name}
            ${CMAKE_CURRENT_BINARY_DIR})
        target_link_libraries(${_lib} PUBLIC libfyaml::libfyaml
            ${ASAN_LINK_OPTS})
    endforeach()
    foreach(_name ${_names})
        foreach(_used ${FYAI_LIB_USES_${_name}})
            target_link_libraries(fyai_lib${_name} PUBLIC fyai_lib${_used})
        endforeach()
    endforeach()

    include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/FyRegex.cmake")
    set(FYAI_REGEX_LIBRARIES "")
    fyai_add_regex_engine(fyai_libschema)

    set(_extern_schema ${FYAI_REGEX_LIBRARIES})
    set(_extern_util OpenSSL::Crypto)
    set(_extern_net CURL::libcurl OpenSSL::SSL OpenSSL::Crypto)
    set(_extern_auth "")
    if(ENABLE_LIBSECRET)
        list(APPEND _extern_auth PkgConfig::LIBSECRET)
        target_compile_definitions(fyai_libauth PUBLIC HAVE_LIBSECRET)
    endif()
    if(APPLE)
        list(APPEND _extern_auth
            "-framework Security" "-framework CoreFoundation")
    endif()
    foreach(_name util net auth)
        target_link_libraries(fyai_lib${_name} PUBLIC ${_extern_${_name}})
    endforeach()

    if(NOT FYAI_HIDE_LIB_SYMBOLS)
        foreach(_name ${_names})
            set_target_properties(fyai_lib${_name} PROPERTIES
                OUTPUT_NAME fy${_name}
                ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/libfy")
            add_library(fyai_fy${_name} ALIAS fyai_lib${_name})
        endforeach()
        return()
    endif()

    foreach(_name ${_names})
        set(_lib fyai_lib${_name})
        set(_merged "${CMAKE_CURRENT_BINARY_DIR}/libfy/libfy${_name}.o")
        # Mach-O: the partial link makes hidden symbols local by itself.
        # Fil-C has its own symbol names, so it keeps them all.
        set(_localize "")
        if(NOT APPLE AND NOT FYAI_FILC)
            set(_localize COMMAND ${CMAKE_OBJCOPY} --localize-hidden
                "${_merged}")
        endif()
        add_custom_command(OUTPUT "${_merged}"
            COMMAND ${CMAKE_COMMAND} -E make_directory
                "${CMAKE_CURRENT_BINARY_DIR}/libfy"
            COMMAND ${CMAKE_C_COMPILER} -r -nostdlib -o "${_merged}"
                "$<TARGET_OBJECTS:${_lib}>"
            ${_localize}
            DEPENDS ${_lib} "$<TARGET_OBJECTS:${_lib}>"
            COMMAND_EXPAND_LISTS VERBATIM)
        add_library(fyai_fy${_name} STATIC "${_merged}")
        set_target_properties(fyai_fy${_name} PROPERTIES
            LINKER_LANGUAGE C OUTPUT_NAME fy${_name}
            ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/libfy")
    endforeach()
    foreach(_name ${_names})
        foreach(_used ${FYAI_LIB_USES_${_name}})
            target_link_libraries(fyai_fy${_name} PUBLIC fyai_fy${_used})
        endforeach()
        target_link_libraries(fyai_fy${_name} PUBLIC libfyaml::libfyaml
            ${_extern_${_name}})
    endforeach()
endfunction()
