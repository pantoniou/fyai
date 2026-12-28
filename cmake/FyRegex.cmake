# SPDX-License-Identifier: MIT
#
# The engine of the regular expressions of libfyschema. The default is
# libregexp of QuickJS, which reads the ECMAScript dialect that JSON Schema
# names. Its sources are in lib/libfyschema/3rdparty/quickjs.

set(FYAI_REGEX_ENGINE "libregexp" CACHE STRING
    "Regular expression engine of the schema checks: libregexp or pcre2")
set_property(CACHE FYAI_REGEX_ENGINE PROPERTY STRINGS libregexp pcre2)

# Give the engine to the schema library target @lib.
function(fyai_add_regex_engine lib)
    if(FYAI_REGEX_ENGINE STREQUAL "pcre2")
        find_package(PkgConfig REQUIRED)
        pkg_check_modules(PCRE2 REQUIRED IMPORTED_TARGET libpcre2-8)
        # A system can have the library and its .pc file, but no header.
        set(CMAKE_REQUIRED_INCLUDES ${PCRE2_INCLUDE_DIRS})
        set(CMAKE_REQUIRED_DEFINITIONS -DPCRE2_CODE_UNIT_WIDTH=8)
        check_include_file(pcre2.h FYAI_HAVE_PCRE2_H)
        if(NOT FYAI_HAVE_PCRE2_H)
            message(FATAL_ERROR "FYAI_REGEX_ENGINE=pcre2: pcre2.h not found; "
                "install the development files of PCRE2")
        endif()
        target_compile_definitions(${lib} PRIVATE FYAI_REGEX_PCRE2)
        target_link_libraries(${lib} PUBLIC PkgConfig::PCRE2)
        set(FYAI_REGEX_LIBRARIES PkgConfig::PCRE2 PARENT_SCOPE)
        return()
    endif()
    if(NOT FYAI_REGEX_ENGINE STREQUAL "libregexp")
        message(FATAL_ERROR "unknown FYAI_REGEX_ENGINE ${FYAI_REGEX_ENGINE}")
    endif()

    set(_dir "${CMAKE_CURRENT_SOURCE_DIR}/lib/libfyschema/3rdparty/quickjs")
    set(_sources
        "${_dir}/libregexp.c"
        "${_dir}/libunicode.c"
        "${_dir}/cutils.c")
    # Third-party code: its warnings are not ours.
    set_source_files_properties(${_sources} PROPERTIES COMPILE_OPTIONS "-w")
    target_sources(${lib} PRIVATE ${_sources})
    target_include_directories(${lib} SYSTEM PRIVATE "${_dir}")
    # MIT asks that the notice goes with each copy, a binary too.
    if(NOT lib STREQUAL "fyai_test")
        install(FILES "${_dir}/LICENSE"
            DESTINATION "${CMAKE_INSTALL_DATAROOTDIR}/licenses/fyai"
            RENAME LICENSE.quickjs)
    endif()
endfunction()
