# SPDX-License-Identifier: MIT
#
# External specification test suites, as libfyaml does them: each suite is
# pinned to a commit, fetched at configure time, and each of its files is a
# CTest test. Without the network, configure with -DENABLE_NETWORK=OFF.

option(ENABLE_NETWORK "Enable tests requiring network access" ON)

set(JSONSCHEMA_TESTSUITEURL
    "https://github.com/json-schema-org/JSON-Schema-Test-Suite"
    CACHE STRING "Repository of the JSON Schema Test Suite")
set(JSONSCHEMA_TESTSUITECHECKOUT "5010d028b8ad1ae1cce4ee85e495730cd38f374a"
    CACHE STRING "Commit of the JSON Schema Test Suite")

# Add the tests spec/jsonschema/FILE, labelled "spec" and "libfyschema".
function(fyai_add_spec_tests)
    if(NOT ENABLE_NETWORK)
        return()
    endif()

    FetchContent_Declare(jsonschema_test_suite
        GIT_REPOSITORY ${JSONSCHEMA_TESTSUITEURL}
        GIT_TAG ${JSONSCHEMA_TESTSUITECHECKOUT})
    message(STATUS "Fetching JSON Schema test suite...")
    FetchContent_MakeAvailable(jsonschema_test_suite)
    set(_dir "${jsonschema_test_suite_SOURCE_DIR}/validation/tests")
    set(_spec "${CMAKE_CURRENT_SOURCE_DIR}/lib/libfyschema/test/spec")

    add_executable(fyai_schema_spec "${_spec}/fyai_schema_spec.c")
    target_link_libraries(fyai_schema_spec PRIVATE fyai_libschema
        Threads::Threads)
    set_property(GLOBAL APPEND PROPERTY FYAI_LIBRARY_TEST_TARGETS
        fyai_schema_spec)

    # The proposals are of no released draft.
    file(GLOB _files RELATIVE "${_dir}" "${_dir}/*.json"
        "${_dir}/optional/*.json")
    if(NOT _files)
        message(FATAL_ERROR "no JSON Schema test files in ${_dir}")
    endif()
    math(EXPR _timeout "60 * ${FYAI_TIMEOUT_SCALE}")
    foreach(_file ${_files})
        string(REGEX REPLACE "\\.json$" "" _name "${_file}")
        set(_test "spec/jsonschema/${_name}")
        add_test(NAME ${_test} COMMAND fyai_schema_spec "${_dir}" "${_file}"
            "${_spec}/jsonschema-xfail.txt")
        set_tests_properties(${_test} PROPERTIES TIMEOUT ${_timeout}
            LABELS "spec;libfyschema")
    endforeach()
endfunction()
