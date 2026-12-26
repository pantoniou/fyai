# vim: set ts=4:sw=4:expandtab:
cmake_minimum_required(VERSION 3.14)

if (POLICY CMP0048)
    cmake_policy(SET CMP0048 NEW) # Allow project(xxx VERSION a.b.c)
endif()

if (POLICY CMP0074)
    cmake_policy(SET CMP0074 NEW) # find_package uses <PackageName>_ROOT variables
endif()

if (POLICY CMP0110)
    cmake_policy(SET CMP0110 NEW) # add_test() supports arbitrary characters in test names
endif()

# Embed an install-time rpath so an installed binary finds its shared
# libraries (libfymd4c, libfyts) at their installed location instead of
# relying on the build tree's rpath.
set(CMAKE_SKIP_BUILD_RPATH FALSE)
set(CMAKE_BUILD_WITH_INSTALL_RPATH FALSE)
set(CMAKE_INSTALL_RPATH_USE_LINK_PATH TRUE)
if(APPLE)
    set(CMAKE_INSTALL_RPATH "@loader_path/../lib")
elseif(UNIX)
    set(CMAKE_INSTALL_RPATH "$ORIGIN/../lib")
endif()

# Get version from git-version-gen
execute_process(
    COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/scripts/git-version-gen" "${CMAKE_CURRENT_SOURCE_DIR}/.tarball-version"
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
    OUTPUT_VARIABLE PROJECT_VERSION
    OUTPUT_STRIP_TRAILING_WHITESPACE
)

# Parse version components
string(REGEX MATCH "^([0-9]+)(\\.([0-9]+)(\\.([0-9]+))?)?([-.](.*))?$" _ "${PROJECT_VERSION}")
set(VERSION_MAJOR "${CMAKE_MATCH_1}")
if("${VERSION_MAJOR}" STREQUAL "")
    # No git history and no .tarball-version: build with a version that says so.
    message(WARNING "cannot derive the version (got '${PROJECT_VERSION}'); using 0.0.0")
    set(VERSION_MAJOR "0")
endif()
if(CMAKE_MATCH_3)
    set(VERSION_MINOR "${CMAKE_MATCH_3}")
else()
    set(VERSION_MINOR "0")
endif()
if(CMAKE_MATCH_5)
    set(VERSION_PATCH "${CMAKE_MATCH_5}")
else()
    set(VERSION_PATCH "0")
endif()
if(CMAKE_MATCH_7)
    set(VERSION_EXTRA "${CMAKE_MATCH_7}")
else()
    set(VERSION_EXTRA "")
endif()

# project() accepts only a numeric version; keep the full string for display.
set(FYAI_VERSION_FULL "${PROJECT_VERSION}")
project(fyai
    LANGUAGES C
    VERSION ${VERSION_MAJOR}.${VERSION_MINOR}.${VERSION_PATCH})

# The sources live in one directory for each component. Every directory is
# on the include path, so a header keeps the name that it always had.
set(FYAI_SRC_DIRS
    ${CMAKE_CURRENT_SOURCE_DIR}/lib/libfyauth
    ${CMAKE_CURRENT_SOURCE_DIR}/lib/libfybuf
    ${CMAKE_CURRENT_SOURCE_DIR}/lib/libfycmd
    ${CMAKE_CURRENT_SOURCE_DIR}/lib/libfydiag
    ${CMAKE_CURRENT_SOURCE_DIR}/lib/libfydiff
    ${CMAKE_CURRENT_SOURCE_DIR}/lib/libfyev
    ${CMAKE_CURRENT_SOURCE_DIR}/lib/libfymcp
    ${CMAKE_CURRENT_SOURCE_DIR}/lib/libfynet
    ${CMAKE_CURRENT_SOURCE_DIR}/lib/libfyrpc
    ${CMAKE_CURRENT_SOURCE_DIR}/lib/libfysandbox
    ${CMAKE_CURRENT_SOURCE_DIR}/lib/libfyschema
    ${CMAKE_CURRENT_SOURCE_DIR}/lib/libfyutil
    ${CMAKE_CURRENT_SOURCE_DIR}/lib/libfyview
    ${CMAKE_CURRENT_SOURCE_DIR}/lib/libfybroker
    ${CMAKE_CURRENT_SOURCE_DIR}/src/auth
    ${CMAKE_CURRENT_SOURCE_DIR}/src/cmd
    ${CMAKE_CURRENT_SOURCE_DIR}/src/core
    ${CMAKE_CURRENT_SOURCE_DIR}/src/events
    ${CMAKE_CURRENT_SOURCE_DIR}/src/front
    ${CMAKE_CURRENT_SOURCE_DIR}/src/host
    ${CMAKE_CURRENT_SOURCE_DIR}/src/loop
    ${CMAKE_CURRENT_SOURCE_DIR}/src/mcp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/net
    ${CMAKE_CURRENT_SOURCE_DIR}/src/provider
    ${CMAKE_CURRENT_SOURCE_DIR}/src/remote
    ${CMAKE_CURRENT_SOURCE_DIR}/src/sandbox
    ${CMAKE_CURRENT_SOURCE_DIR}/src/store
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tools
    ${CMAKE_CURRENT_SOURCE_DIR}/src/transport
)
set(PROJECT_VERSION "${FYAI_VERSION_FULL}")

# A build with no type has no optimisation, and the compiler then skips the
# analyses that CI runs. Build as CI does unless the user names a type.
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# Export compile commands by default for clangd LSP support
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

include(GNUInstallDirs)
include(CheckIncludeFile)
include(CheckFunctionExists)
include(CheckCSourceCompiles)
include(CheckCCompilerFlag)
include(CheckLibraryExists)
include(CheckSymbolExists)
include(CMakeDependentOption)
include(ProcessorCount)
include(CTest)
include(FetchContent)

ProcessorCount(NUM_PROCS)

# Use two workers when processor detection fails.
if(NUM_PROCS EQUAL 0)
    set(NUM_PROCS 2)
endif()

check_c_compiler_flag("-std=gnu2x" FYAI_HAVE_GNU2X)
if(FYAI_HAVE_GNU2X)
    set(FYAI_C_DIALECT "-std=gnu2x")
else()
    set(FYAI_C_DIALECT "-std=gnu11")
endif()

set(FYAI_C_WARNINGS -Wall -Wextra)
check_c_compiler_flag("-Wdeclaration-after-statement" FYAI_HAVE_WDECL_AFTER_STMT)
if(FYAI_HAVE_WDECL_AFTER_STMT)
    list(APPEND FYAI_C_WARNINGS -Wdeclaration-after-statement)
endif()
# A returned address of stack storage, such as fy_sprintfa() text, is NULL
# in an optimized build. GCC detects it only when it optimizes.
check_c_compiler_flag("-Werror=return-local-addr" FYAI_HAVE_WERROR_LOCAL_ADDR)
if(FYAI_HAVE_WERROR_LOCAL_ADDR)
    list(APPEND FYAI_C_WARNINGS -Werror=return-local-addr)
endif()
check_c_compiler_flag("-Werror=return-stack-address" FYAI_HAVE_WERROR_STACK_ADDR)
if(FYAI_HAVE_WERROR_STACK_ADDR)
    list(APPEND FYAI_C_WARNINGS -Werror=return-stack-address)
endif()

# A boolean must be a _Bool in every translation unit, or libfyaml encodes a
# request field as an integer (src/core/fyai_bool.h carries the detail). Force the
# header so that no source file can miss it.
check_c_compiler_flag("-include ${CMAKE_CURRENT_SOURCE_DIR}/src/core/fyai_bool.h"
    FYAI_HAVE_FORCE_INCLUDE)
if(FYAI_HAVE_FORCE_INCLUDE)
    add_compile_options(-include ${CMAKE_CURRENT_SOURCE_DIR}/src/core/fyai_bool.h)
else()
    message(WARNING "cannot force-include src/core/fyai_bool.h: a libc whose "
        "<stdbool.h> makes true an int will send integer request fields")
endif()

set(WITH_LIBFYAML "" CACHE PATH "Path to a libfyaml checkout build directory")
option(FYAI_WITH_LIBFYAML_TAGS "Include fetched libfyaml sources in fyai tags" ON)

# Static modes:
# - FYAI_MOSTLY_STATIC: static fyai deps, dynamic libc. This is the portable
#   glibc build; fully static glibc breaks getaddrinfo/NSS on other hosts.
# - FYAI_STATIC: legacy fully-static link with the host libc.
# - FYAI_MUSL_STATIC: fully-static link intended for a musl toolchain.
option(FYAI_MOSTLY_STATIC "Link fyai deps statically but leave libc dynamic" OFF)
option(FYAI_STATIC "Build a fully static fyai with the host C library" OFF)
option(FYAI_MUSL_STATIC "Build a fully static fyai with a musl toolchain" OFF)

if(FYAI_MUSL_STATIC)
    set(FYAI_STATIC ON CACHE BOOL "" FORCE)
endif()
if(FYAI_STATIC AND FYAI_MOSTLY_STATIC)
    message(FATAL_ERROR "Pick only one of FYAI_STATIC or FYAI_MOSTLY_STATIC")
endif()
set(FYAI_STATIC_DEPS OFF)
if(FYAI_STATIC OR FYAI_MOSTLY_STATIC)
    set(FYAI_STATIC_DEPS ON)
endif()

if(FYAI_STATIC_DEPS)
    find_package(PkgConfig REQUIRED)
endif()

if(FYAI_STATIC_DEPS AND NOT (APPLE AND FYAI_MOSTLY_STATIC))
    set(_FYAI_FIND_LIBRARY_SUFFIXES "${CMAKE_FIND_LIBRARY_SUFFIXES}")
    set(CMAKE_FIND_LIBRARY_SUFFIXES ".a")
    find_library(FYAI_ZLIB_STATIC_LIB
        NAMES z
    )
    set(CMAKE_FIND_LIBRARY_SUFFIXES "${_FYAI_FIND_LIBRARY_SUFFIXES}")
    if(NOT FYAI_ZLIB_STATIC_LIB OR NOT FYAI_ZLIB_STATIC_LIB MATCHES "\\.a$")
        message(FATAL_ERROR
            "static builds require a static zlib archive (libz.a); "
            "found: ${FYAI_ZLIB_STATIC_LIB}")
    endif()
    set(ZLIB_USE_STATIC_LIBS ON)
    set(ZLIB_LIBRARY "${FYAI_ZLIB_STATIC_LIB}" CACHE FILEPATH "" FORCE)
    set(ZLIB_LIBRARY_RELEASE "${FYAI_ZLIB_STATIC_LIB}" CACHE FILEPATH "" FORCE)
endif()

if(ENABLE_ASAN)
  set(HAVE_ASAN 1)
  set(ASAN_C_FLAGS "-fsanitize=address,signed-integer-overflow,undefined" "-fno-omit-frame-pointer")
  set(ASAN_LINK_OPTS ${ASAN_C_FLAGS})
else()
  set(HAVE_ASAN 0)
  set(ASAN_C_FLAGS "")
  set(ASAN_LINK_OPTS ${ASAN_C_FLAGS})
endif()

# Find libfyaml
if(FYAI_STATIC_DEPS)
    # A static link must pull the libfyaml archive (.a), not the shared
    # imported target that find_package's CONFIG package exposes (ld refuses
    # to statically link a .so). Resolve the archive and headers via
    # pkg-config, then build an INTERFACE target around the .a explicitly.
    pkg_check_modules(LIBFYAMLPC REQUIRED libfyaml)
    find_library(LIBFYAML_STATIC_LIB
        NAMES libfyaml.a fyaml
        HINTS ${LIBFYAMLPC_LIBDIR} ${LIBFYAMLPC_LIBRARY_DIRS}
    )
    if(NOT LIBFYAML_STATIC_LIB OR NOT LIBFYAML_STATIC_LIB MATCHES "\\.a$")
        message(FATAL_ERROR
            "static builds require a static libfyaml archive (libfyaml.a); "
            "found: ${LIBFYAML_STATIC_LIB}")
    endif()
    add_library(libfyaml::libfyaml INTERFACE IMPORTED)
    add_library(libfyaml::fyaml ALIAS libfyaml::libfyaml)
    # The archive pulls in libm (trunc et al.); pkg-config does not record it.
    set_target_properties(libfyaml::libfyaml PROPERTIES
        INTERFACE_INCLUDE_DIRECTORIES "${LIBFYAMLPC_INCLUDE_DIRS}"
        INTERFACE_LINK_LIBRARIES "${LIBFYAML_STATIC_LIB};m"
    )
elseif(WITH_LIBFYAML)
    find_package(libfyaml 1.0 REQUIRED CONFIG
        PATHS "${WITH_LIBFYAML}"
        NO_DEFAULT_PATH
    )
else()
    find_package(libfyaml 1.0 QUIET)
endif()

if(NOT FYAI_STATIC_DEPS AND NOT libfyaml_FOUND)
    # Fall back to pkg-config
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
        pkg_check_modules(LIBFYAML QUIET libfyaml)
    endif()

    if(LIBFYAML_FOUND)
        # Create imported target for consistency
        add_library(libfyaml::libfyaml INTERFACE IMPORTED)
        set_target_properties(libfyaml::libfyaml PROPERTIES
            INTERFACE_INCLUDE_DIRECTORIES "${LIBFYAML_INCLUDE_DIRS}"
            INTERFACE_LINK_LIBRARIES "${LIBFYAML_LIBRARIES}"
            INTERFACE_LINK_DIRECTORIES "${LIBFYAML_LIBRARY_DIRS}"
            INTERFACE_COMPILE_OPTIONS "${LIBFYAML_CFLAGS_OTHER}"
        )
    endif()
endif()

if(NOT TARGET libfyaml::libfyaml)
    if(FYAI_WITH_LIBFYAML_TAGS)
        set(LIBFYAML_ENABLE_TAGS ON CACHE BOOL "Add libfyaml tags helper targets" FORCE)
    endif()
    set(_FYAI_BUILD_TESTING "${BUILD_TESTING}")
    set(BUILD_TESTING OFF)
    FetchContent_Declare(libfyaml
        GIT_REPOSITORY https://github.com/pantoniou/libfyaml
        GIT_TAG 39e4a3dccdf5af6215089bcea2dd1d8f2a82ac08
    )
    FetchContent_MakeAvailable(libfyaml)
    set(BUILD_TESTING "${_FYAI_BUILD_TESTING}")
    unset(_FYAI_BUILD_TESTING)
endif()

# A fully static fyai links only the *_static targets of the fetched deps, but
# libfymd4c/libfyts still build their shared .so by default - and that .so can
# not link the non-PIC static libfyaml.a (ld: "recompile with -fPIC"). Build the
# whole fetched tree static so only the archives we actually use are produced.
if(FYAI_STATIC_DEPS)
    set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
endif()

# One line per libfy* dependency: name and pinned git tag. fyai_fy_dep()
# (cmake/FyDeps.cmake) reuses an existing target, else an installed package,
# else fetches the tag; FYAI_LIB<NAME>_TARGET picks the _static target when
# FYAI_STATIC_DEPS is on. libfypalette comes first: libfymd4c and
# libfymermaid consume it.
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/FyDeps.cmake)
fyai_fy_dep(libfypalette 499ac1134a12cc55bdf311c10b7a6734c6cbfa95)
fyai_fy_dep(libfymd4c f5da8a7648aa929a293291ea155a8a1737bee6b3)

if(FYAI_STATIC_DEPS AND TARGET libfyaml::fyaml_static)
    set_target_properties(libfyaml::fyaml_static PROPERTIES
        INTERFACE_LINK_LIBRARIES "Threads::Threads;m")
endif()

fyai_fy_dep(libfymermaid 9026f951a862c795c54f9f6710ecae4b874e2610)
fyai_fy_dep(libfytimui f6fd118b263d853920b63565ee677f8b609bc8e1)
# libfyvterm: the terminal emulator behind the terminal view and the terminal
# rendering tests.
fyai_fy_dep(libfyvterm 9cf7480bc54b1424823b0ecc6d6f5451b394828e)

# Fetch and build a minimal libcurl from source as a static archive linked
# straight into fyai: OpenSSL TLS + zlib only, with the curl CLI and the heavy
# optional deps (HTTP/2, libssh, ldap, rtmp, psl, brotli, idn2, gssapi) disabled
# so the link needs only the OpenSSL/zlib archives, not curl's whole transitive
# chain. Exposes the CURL::libcurl target the fyai link expects, same as
# find_package(CURL). OpenSSL linkage (static vs the system .so) is left to the
# caller via OPENSSL_USE_STATIC_LIBS.
function(fyai_fetch_curl)
    set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
    set(BUILD_STATIC_LIBS ON CACHE BOOL "" FORCE)
    set(BUILD_CURL_EXE OFF CACHE BOOL "" FORCE)
    set(CURL_USE_OPENSSL ON CACHE BOOL "" FORCE)
    set(CURL_ZLIB ON CACHE STRING "" FORCE)
    set(CURL_USE_LIBSSH2 OFF CACHE BOOL "" FORCE)
    set(CURL_USE_LIBSSH OFF CACHE BOOL "" FORCE)
    set(CURL_USE_LIBPSL OFF CACHE BOOL "" FORCE)
    set(CURL_USE_GSSAPI OFF CACHE BOOL "" FORCE)
    set(USE_NGHTTP2 OFF CACHE BOOL "" FORCE)
    set(USE_LIBIDN2 OFF CACHE BOOL "" FORCE)
    set(CURL_BROTLI OFF CACHE BOOL "" FORCE)
    set(CURL_ZSTD OFF CACHE BOOL "" FORCE)
    set(CURL_DISABLE_LDAP ON CACHE BOOL "" FORCE)
    set(CURL_DISABLE_LDAPS ON CACHE BOOL "" FORCE)
    set(USE_LIBRTMP OFF CACHE BOOL "" FORCE)

    FetchContent_Declare(curl
        GIT_REPOSITORY https://github.com/curl/curl
        GIT_TAG curl-8_22_0
    )
    FetchContent_MakeAvailable(curl)
endfunction()

# Find libcurl. A static fyai always builds curl from source (with static
# OpenSSL). A shared fyai prefers the system libcurl, but falls back to the same
# from-source build when none is installed - so a virgin toolchain still builds
# (needing only OpenSSL/zlib, not a libcurl-dev package).
if(FYAI_STATIC_DEPS)
    set(OPENSSL_USE_STATIC_LIBS ON)
    fyai_fetch_curl()
else()
    find_package(CURL QUIET)
    if(NOT CURL_FOUND)
        message(STATUS
            "libcurl not found; building a minimal static libcurl from source")
        fyai_fetch_curl()
    endif()
endif()

option(ENABLE_ASAN "Enable ASAN support" OFF)
option(BUILD_TESTING "Build tests" ON)
option(ENABLE_LIBSECRET "Store credentials in the Linux Secret Service" OFF)
option(FYAI_WEB "Build the web page with the rest" OFF)
option(FYAI_MCP_CONFORMANCE
    "Add the MCP conformance suite to the tests (node 22, network)" OFF)
option(FYAI_DESKTOP "Package the desktop app and install it (needs FYAI_WEB, Linux)" OFF)

set(FYAI_PROGRAMS fyai)

# Report the five most complex functions when pmccabe is available.
find_program(FYAI_PMCCABE_EXECUTABLE pmccabe)
if(FYAI_PMCCABE_EXECUTABLE)
    add_custom_target(pmccabe
        COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/scripts/pmccabe-scan.sh"
            "${FYAI_PMCCABE_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/src"
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
        VERBATIM)
endif()

# Embed a source file as a byte array in a generated header:
#   fyai_embed(SYMBOL header.inc path/relative/to/source)
# The header defines SYMBOL[] and SYMBOL_LEN. A change of the file configures
# again, which writes the header again.
function(fyai_embed symbol header path)
    set(_src "${CMAKE_CURRENT_SOURCE_DIR}/${path}")
    file(READ "${_src}" _hex HEX)
    string(REGEX REPLACE "([0-9a-fA-F][0-9a-fA-F])" "0x\\1," _bytes "${_hex}")
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/${header}"
        "/* Generated from ${_src}. */\n"
        "static const unsigned char ${symbol}[] = {\n"
        "${_bytes}"
        "\n};\n"
        "static const size_t ${symbol}_LEN = sizeof(${symbol});\n"
    )
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_src}")
endfunction()

# Markdown styling and theming are fully delegated to libfymd4c's embedded theme
# catalogue (selected by the display/theme config key); fyai ships no
# styling YAML of its own.

# Embed the vendored provider/model catalogue snapshot (a scrape-providers
# document) as the out-of-the-box fallback; `fyai catalog import` supersedes
# it with an arena-resident catalogue.
fyai_embed(FYAI_EMBEDDED_CATALOG embedded_catalog.inc data/catalog.yaml)

# Embed the catalogue schema that a catalogue edit is checked against.
fyai_embed(FYAI_EMBEDDED_CATALOG_SCHEMA embedded_catalog_schema.inc
    data/catalog.schema.yaml)

# Embed the sample configuration so `fyai init` with no config file has a
# sensible starting document instead of committing an empty config.
fyai_embed(FYAI_EMBEDDED_CONFIG embedded_config.inc config.yaml.sample)

# Embed the config document JSON Schema (`fyai config validate`).
fyai_embed(FYAI_EMBEDDED_CONFIG_SCHEMA embedded_config_schema.inc
    data/config.schema.yaml)

# Embed the built-in tool specifications in wire shape.
fyai_embed(FYAI_EMBEDDED_TOOLS embedded_tools.inc data/tools.yaml)
# Embed the canned decisions: options and deciders (src/core/fyai_decider.c).
fyai_embed(FYAI_EMBEDDED_DECISIONS embedded_decisions.inc data/decisions.yaml)
# Embed the built-in image converters (src/core/fyai_imgconv.c).
fyai_embed(FYAI_EMBEDDED_CONVERTERS embedded_converters.inc data/converters.yaml)
fyai_embed(FYAI_EMBEDDED_APPARMOR embedded_apparmor.inc data/apparmor.in)

# Embed the page document that the page renderer transcribes.
fyai_embed(FYAI_EMBEDDED_PAGE embedded_page.inc data/page.yaml)

# Embed the schema that a page document is checked against when it loads.
fyai_embed(FYAI_EMBEDDED_PAGE_SCHEMA embedded_page_schema.inc
    data/page.schema.yaml)

# Embed the schema that the front matter of an imported skill is checked against.
fyai_embed(FYAI_EMBEDDED_SKILL_SCHEMA embedded_skill_schema.inc
    data/skill.schema.yaml)

# Embed the command definitions and their schema (src/cmd/fyai_cmd.c).
fyai_embed(FYAI_EMBEDDED_COMMANDS embedded_commands.inc data/commands.yaml)

# Prebuilt images of the two large documents, which are parsed at every start
# otherwise (src/core/fyai_image.h). fyai_mkimage runs on the build host, so a
# cross build embeds empty images and parses the text.
set(FYAI_IMAGE_INCS
    "${CMAKE_CURRENT_BINARY_DIR}/embedded_commands_image.inc"
    "${CMAKE_CURRENT_BINARY_DIR}/embedded_catalog_image.inc")
if(CMAKE_CROSSCOMPILING)
    foreach(_inc _sym IN ZIP_LISTS FYAI_IMAGE_INCS "FYAI_IMAGE_COMMANDS;FYAI_IMAGE_CATALOG")
        file(WRITE "${_inc}"
            "static unsigned char ${_sym}[1] = { 0 };\n"
            "static const size_t ${_sym}_LEN = 0;\n")
    endforeach()
else()
    add_executable(fyai_mkimage tools/fyai_mkimage.c)
    target_compile_options(fyai_mkimage PRIVATE ${FYAI_C_DIALECT}
        ${FYAI_C_WARNINGS})
    target_compile_definitions(fyai_mkimage PRIVATE _GNU_SOURCE)
    target_include_directories(fyai_mkimage PRIVATE
        ${FYAI_SRC_DIRS})
    target_link_libraries(fyai_mkimage PRIVATE libfyaml::libfyaml)
    add_custom_command(
        OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/embedded_commands_image.inc"
        COMMAND fyai_mkimage "${CMAKE_CURRENT_SOURCE_DIR}/data/commands.yaml"
            "${CMAKE_CURRENT_BINARY_DIR}/embedded_commands_image.inc"
            FYAI_IMAGE_COMMANDS
        DEPENDS fyai_mkimage "${CMAKE_CURRENT_SOURCE_DIR}/data/commands.yaml"
        COMMENT "Building the image of the command definitions" VERBATIM)
    add_custom_command(
        OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/embedded_catalog_image.inc"
        COMMAND fyai_mkimage "${CMAKE_CURRENT_SOURCE_DIR}/data/catalog.yaml"
            "${CMAKE_CURRENT_BINARY_DIR}/embedded_catalog_image.inc"
            FYAI_IMAGE_CATALOG
        DEPENDS fyai_mkimage "${CMAKE_CURRENT_SOURCE_DIR}/data/catalog.yaml"
        COMMENT "Building the image of the catalogue" VERBATIM)
endif()

# The seccomp filter that denies UDP where Landlock has no UDP right. The tool
# only assembles labels into offsets, so its output holds C expressions that
# the target compiler evaluates. A cross build has no such filter.
set(FYAI_SECCOMP_INC "${CMAKE_CURRENT_BINARY_DIR}/embedded_seccomp_udp.inc")
if(CMAKE_CROSSCOMPILING)
    file(WRITE "${FYAI_SECCOMP_INC}" "/* No filter in a cross build. */\n")
else()
    add_executable(fyai_mkseccomp tools/fyai_mkseccomp.c)
    target_compile_options(fyai_mkseccomp PRIVATE ${FYAI_C_DIALECT}
        ${FYAI_C_WARNINGS})
    add_custom_command(
        OUTPUT "${FYAI_SECCOMP_INC}"
        COMMAND fyai_mkseccomp "${FYAI_SECCOMP_INC}"
        DEPENDS fyai_mkseccomp
        COMMENT "Building the seccomp filter" VERBATIM)
endif()
list(APPEND FYAI_IMAGE_INCS "${FYAI_SECCOMP_INC}")
fyai_embed(FYAI_EMBEDDED_COMMAND_SCHEMA embedded_command_schema.inc
    data/command.schema.yaml)

# Generate config.h
configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/config.h.in"
    "${CMAKE_CURRENT_BINARY_DIR}/config.h"
)

# fyai
find_package(OpenSSL REQUIRED COMPONENTS Crypto SSL)
# A static libcrypto can list zstd among its private libraries, and a bare
# -lzstd selects the shared library. Link the archive so that the executable
# keeps only the system libraries.
if(FYAI_STATIC_DEPS AND CMAKE_SYSTEM_NAME STREQUAL "Linux" AND
   TARGET OpenSSL::Crypto)
    find_library(FYAI_ZSTD_STATIC NAMES libzstd.a)
    get_target_property(_fyai_ossl_libs OpenSSL::Crypto
        INTERFACE_LINK_LIBRARIES)
    if(FYAI_ZSTD_STATIC AND _fyai_ossl_libs)
        list(TRANSFORM _fyai_ossl_libs REPLACE "^(-l)?zstd$"
            "${FYAI_ZSTD_STATIC}")
        set_property(TARGET OpenSSL::Crypto PROPERTY
            INTERFACE_LINK_LIBRARIES "${_fyai_ossl_libs}")
    endif()
endif()
if(ENABLE_LIBSECRET)
    if(FYAI_STATIC_DEPS)
        message(FATAL_ERROR "ENABLE_LIBSECRET is incompatible with static dependency builds")
    endif()
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(LIBSECRET REQUIRED IMPORTED_TARGET libsecret-1)
endif()
# The event-poll layer: one backend-independent core plus exactly one native
# backend. else() rather than a UNIX check on purpose - an unsupported platform
# then fails at link with a clear missing symbol instead of quietly building a
# loop with no backend behind it.
# The event layer reports through the diagnostic layer, so any target that
# links it needs fyai_diag.c as well.
set(FYAI_DIAG_SOURCES lib/libfydiag/fyai_diag.c lib/libfyutil/fyai_path.c)
set(FYAI_EVENT_SOURCES lib/libfyev/fyai_event.c lib/libfyev/fyai_event_dump.c
    lib/libfyev/fyai_proc.c
    lib/libfyev/fyai_pidfd_linux.c lib/libfyev/fyai_pidfd_none.c)
if(APPLE)
    list(APPEND FYAI_EVENT_SOURCES lib/libfyev/fyai_event_mac.c)
else()
    list(APPEND FYAI_EVENT_SOURCES lib/libfyev/fyai_event_linux.c)
endif()

# List the production sources except src/core/main.c.
# Use this list for the fyai and fyai_test binaries.
# execinfo/backtrace() for the fatal-signal backtrace (fyai_crash.c).
check_include_file("execinfo.h" HAVE_EXECINFO)
if(HAVE_EXECINFO)
    check_function_exists(backtrace HAVE_BACKTRACE)
    check_function_exists(backtrace_symbols_fd HAVE_BACKTRACE_SYMBOLS_FD)
endif()
if(HAVE_EXECINFO AND HAVE_BACKTRACE AND HAVE_BACKTRACE_SYMBOLS_FD)
    set(FYAI_HAVE_BACKTRACE ON)
else()
    set(FYAI_HAVE_BACKTRACE OFF)
endif()
message(STATUS "fyai: crash backtrace ${FYAI_HAVE_BACKTRACE}")

set(FYAI_SOURCES
    lib/libfyview/fyai_cas.c
    src/host/fyai_host.c
    src/host/fyai_host_linux.c
    src/host/fyai_host_macos.c
    src/host/fyai_host_none.c
    lib/libfyview/fyai_cas_linux.c
    lib/libfyview/fyai_cas_macos.c
    lib/libfyview/fyai_cas_none.c
    lib/libfyview/fyai_scratch.c
    lib/libfyview/fyai_ignore.c
    lib/libfyview/fyai_view_fs.c
    lib/libfyview/fyai_manifest.c
    lib/libfyview/fyai_wire.c
    src/store/fyai_fleet.c
    lib/libfyview/fyai_project.c
    lib/libfyview/fyai_project_diff.c
    lib/libfyview/fyai_project_capture.c
    lib/libfyview/fyai_project_capture_linux.c
    lib/libfyview/fyai_project_capture_macos.c
    lib/libfyview/fyai_project_capture_none.c
    lib/libfyview/fyai_fsview.c
    lib/libfyview/fyai_fsview_linux.c
    lib/libfysandbox/fyai_ns_linux.c
    lib/libfysandbox/fyai_ns_none.c
    lib/libfyview/fyai_fsview_macos.c
    lib/libfyview/fyai_fsview_none.c
    lib/libfyview/fyai_view_apply.c
    src/sandbox/fyai_view_gc.c
    ${FYAI_EVENT_SOURCES}
    src/core/fyai_crash.c
    src/front/fyai_display.c
    src/store/fyai_import.c
    src/store/fyai_foreign_import.c
    src/front/fyai_flow.c
    src/front/fyai_output.c
    src/core/fyai.c
    src/tools/fyai_agent.c
    src/remote/fyai_acp.c
    src/front/fyai_uimodel.c
    src/front/fyai_uilog.c
    src/front/fyai_uiwork.c
    src/front/fyai_uitranscript.c
    src/front/fyai_uidraw.c
    src/front/fyai_tool_meter.c
    src/front/fyai_tool_intake.c
    src/remote/fyai_remote.c
    src/remote/fyai_fleet_ops.c
    src/remote/fyai_fleet_stream.c
    src/remote/fyai_term_host.c
    src/remote/fyai_call_pane.c
    src/remote/fyai_fleet_watch.c
    src/remote/fyai_agents_source.c
    src/remote/fyai_source_listen.c
    src/remote/fyai_remote_server.c
    src/remote/fyai_remote_ui.c
    lib/libfynet/fyai_net.c
    lib/libfynet/fyai_ws.c
    lib/libfynet/fyai_tls.c
    src/remote/fyai_remote_key.c
    lib/libfynet/fyai_httpd.c
    lib/libfynet/fyai_ws_client.c
    src/remote/fyai_remote_http.c
    src/remote/fyai_remote_relay.c
    src/remote/fyai_claude_sdk.c
    src/tools/fyai_structured.c
    src/tools/fyai_settings.c
    src/tools/fyai_fleet_tool.c
    src/tools/fyai_history.c
    src/tools/fyai_history_tool.c
    src/tools/fyai_decide_tool.c
    src/tools/fyai_agents.c
    src/tools/fyai_ask.c
    src/loop/fyai_event_fmt.c
    src/tools/fyai_asks.c
    src/tools/fyai_todo.c
    src/tools/fyai_skill.c
    src/core/fyai_media.c
    src/core/fyai_cmdjob.c
    src/core/fyai_imgconv.c
    src/store/fyai_branch.c
    src/store/fyai_query.c
    src/store/fyai_merge.c
    lib/libfydiff/fyai_diff.c
    lib/libfydiag/fyai_diag.c
    lib/libfyutil/fyai_path.c
    src/core/fyai_log.c
    src/front/fyai_markdown.c
    src/front/fyai_chrome.c
    src/front/fyai_marker.c
    src/front/fyai_gfx.c
    src/front/fyai_mdimage.c
    src/front/fyai_paste.c
    src/front/fyai_ui.c
    src/front/fyai_workpane.c
    src/front/fyai_page.c
    src/front/fyai_panel.c
    src/front/fyai_transcript_view.c
    src/events/fyai_evcore.c
    src/events/fyai_inbox.c
    lib/libfymcp/fyai_mcp.c
    lib/libfymcp/fyai_mcp_conn.c
    lib/libfymcp/fyai_mcp_catalog.c
    lib/libfymcp/fyai_mcp_authz.c
    lib/libfymcp/fyai_mcp_events.c
    lib/libfymcp/fyai_mcp_host.c
    src/mcp/fyai_mcp_host_fyai.c
    src/mcp/fyai_mcp_feed_fyai.c
    lib/libfymcp/fyai_mcp_call.c
    lib/libfymcp/fyai_mcp_source.c
    src/mcp/fyai_mcp_tools.c
    lib/libfymcp/fyai_mcp_server.c
    lib/libfymcp/fyai_mcp_channel.c
    lib/libfymcp/fyai_mcp_elicit.c
    src/mcp/fyai_mcp_skills.c
    src/auth/fyai_mcp_oauth.c
    lib/libfyauth/fyai_mcp_oauth_spec.c
    lib/libfyauth/fyai_jose.c
    lib/libfyauth/fyai_dpop.c
    lib/libfymcp/fyai_mcp_grant.c
    lib/libfyauth/fyai_mcp_oauth_urls.c
    src/mcp/fyai_mcp_import.c
    lib/libfyrpc/fyai_jsonrpc.c
    lib/libfydiff/fyai_patch.c
    src/core/fyai_prof.c
    src/provider/fyai_grammar.c
    src/provider/fyai_grammar_chat.c
    src/provider/fyai_grammar_messages.c
    src/provider/fyai_grammar_claude_code.c
    src/provider/fyai_claude_cli.c
    src/provider/fyai_codex_cli.c
    src/provider/fyai_grammar_responses.c
    src/provider/fyai_provider.c
    src/core/fyai_render.c
    lib/libfysandbox/fyai_sandbox.c
    lib/libfysandbox/fyai_sandbox_linux.c
    lib/libfysandbox/fyai_sandbox_macos.c
    lib/libfysandbox/fyai_sandbox_none.c
    src/sandbox/fyai_scope.c
    lib/libfysandbox/fyai_cover.c
    lib/libfysandbox/fyai_cover_linux.c
    lib/libfysandbox/fyai_cover_none.c
    lib/libfysandbox/fyai_orphan_linux.c
    lib/libfysandbox/fyai_orphan_none.c
    src/sandbox/fyai_home.c
    src/sandbox/fyai_sandbox_profile.c
    src/front/fyai_session.c
    src/front/fyai_browser.c
    src/front/fyai_sink.c
    src/front/fyai_sink_frames.c
    src/store/fyai_storage.c
    src/provider/fyai_stream.c
    src/front/fyai_term.c
    src/loop/fyai_wait.c
    src/loop/fyai_waitq.c
    src/loop/fyai_waitq.c
    src/front/fyai_terminal.c
    src/front/fyai_resume_report.c
    src/front/fyai_pstatus.c
    src/front/fyai_terminal_session.c
    src/front/fyai_terminal_view.c
    lib/libfyschema/fyai_schema.c
    src/tools/fyai_tools.c
    src/sandbox/fyai_shell_sandbox.c
    src/tools/fyai_tool_child.c
    src/tools/fyai_shell_session.c
    src/front/fyai_tools_focus.c
    src/front/fyai_agent_view.c
    src/tools/fyai_tool_job.c
    src/tools/fyai_tool_spec.c
    src/tools/fyai_tool_registry.c
    src/tools/fyai_monitor.c
    src/tools/fyai_monitor_source.c
    src/tools/fyai_subagents_source.c
    src/tools/fyai_pending.c
    src/provider/fyai_mock.c
    src/front/fyai_cast.c
    src/front/fyai_ptydrv.c
    src/front/fyai_ptyscr.c
    src/core/fyai_builtin.c
    src/tools/fyai_tool_template.c
    src/core/fyai_turn.c
    src/provider/fyai_reqcache.c
    lib/libfybuf/fyai_buf.c
    lib/libfyutil/fyai_utf8.c
    lib/libfyutil/fyai_json.c
    lib/libfyutil/fyai_base64.c
    lib/libfyutil/fyai_mem.c
    lib/libfyutil/fyai_hex.c
    lib/libfyutil/fyai_memfd.c
    lib/libfyutil/fyai_file.c
    lib/libfyutil/fyai_random.c
    src/core/utils.c
    src/core/fyai_app.c
    src/store/fyai_arena.c
    lib/libfyutil/fyai_transient.c
    src/tools/fyai_shell_capture.c
    src/front/fyai_editor.c
    src/provider/fyai_catalog.c
    src/provider/fyai_catalog_refresh.c
    src/provider/fyai_model_list.c
    src/provider/fyai_model_list_anthropic.c
    src/provider/fyai_model_list_google.c
    src/provider/fyai_model_list_openai.c
    src/provider/fyai_model_list_opencode.c
    src/provider/fyai_model_list_openrouter.c
    src/provider/fyai_access.c
    src/provider/fyai_provider_error.c
    src/core/fyai_cost.c
    src/core/fyai_config.c
    lib/libfynet/fyai_curl.c
    lib/libfynet/fyai_httputil.c
    src/provider/fyai_xfer.c
    lib/libfybroker/fyai_transport.c
    lib/libfybroker/fyai_transport_os_linux.c
    lib/libfybroker/fyai_transport_os_none.c
    lib/libfybroker/fyai_transport_msg.c
    lib/libfybroker/fyai_transport_server.c
    src/transport/fyai_transport_host.c
    lib/libfybroker/fyai_transport_ctl.c
    src/transport/fyai_transport_verb.c
    lib/libfybroker/fyai_transport_client.c
    src/transport/fyai_transport_cfg.c
    src/transport/fyai_transport_boot.c
    src/auth/fyai_auth.c
    src/auth/fyai_sub.c
    src/auth/fyai_sub_chatgpt.c
    src/auth/fyai_sub_claude.c
    src/auth/fyai_sub_go.c
    src/auth/fyai_cred.c
    lib/libfyauth/fyai_oauth.c
    lib/libfyauth/fyai_idtoken.c
    src/auth/fyai_auth_util.c
    src/auth/fyai_secret.c
    lib/libfyauth/fyai_secret_store.c
    lib/libfyauth/fyai_secret_keyctl.c
    lib/libfyauth/fyai_secret_keychain.c
    lib/libfyauth/fyai_secret_libsecret.c
    lib/libfyauth/fyai_secret_none.c
    lib/libfybroker/fyai_redact.c
    lib/libfycmd/fyai_cmddef.c
    lib/libfycmd/fyai_cmdparse.c
    lib/libfycmd/fyai_cmdusage.c
    lib/libfycmd/fyai_cmdline.c
    lib/libfycmd/fyai_cmdcomplete.c
    src/cmd/fyai_cmd.c
    src/cmd/fyai_cmd_auth.c
    src/cmd/fyai_cmd_branch.c
    src/cmd/fyai_cmd_inbox.c
    src/cmd/fyai_cmd_catalog.c
    src/cmd/fyai_cmd_schema.c
    src/cmd/fyai_cmd_complete.c
    src/cmd/fyai_cmd_config.c
    src/cmd/fyai_cmd_help.c
    src/cmd/fyai_cmd_mcp.c
    src/cmd/fyai_cmd_event.c
    src/cmd/fyai_cmd_session.c
    src/cmd/fyai_cmd_fleet_top.c
    src/cmd/fyai_cmd_fleet_watch.c
    src/cmd/fyai_cmd_session_terminal.c
    src/cmd/fyai_cmd_session_call.c
    src/cmd/fyai_cmd_media.c
    src/cmd/fyai_cmd_skill.c
    src/cmd/fyai_cmd_page.c
    src/cmd/fyai_cmd_misc.c
    src/cmd/fyai_cmd_source.c
    src/cmd/fyai_cmd_source_decide.c
    src/cmd/fyai_cmd_decide.c
    src/core/fyai_decider.c
    src/core/fyai_selfjob.c
    src/core/fyai_systemone.c
    src/cmd/fyai_cmd_query.c
    src/cmd/fyai_cmd_cast.c
    src/front/fyai_cast_file.c
    src/front/fyai_cast_player.c
    src/cmd/fyai_cmd_store.c
    src/cmd/fyai_cmd_view.c
    src/cmd/fyai_cmd_fsview.c
)

install(PROGRAMS scripts/git-remote-fyai DESTINATION bin/)

add_executable(fyai
    src/core/main.c
    ${FYAI_SOURCES}
    ${FYAI_IMAGE_INCS}
)
# The embedded data is fixed by a build: check it one time here, not at every
# start. A build for another machine cannot run fyai.
if(NOT CMAKE_CROSSCOMPILING)
    add_custom_command(TARGET fyai POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E env
            HOME=${CMAKE_CURRENT_BINARY_DIR}
            XDG_CONFIG_HOME=${CMAKE_CURRENT_BINARY_DIR}
            XDG_DATA_HOME=${CMAKE_CURRENT_BINARY_DIR}
            $<TARGET_FILE:fyai> __check-builtins
        WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
        COMMENT "Checking the embedded data"
        VERBATIM)
endif()

# Write the command reference, doc/commands.md, from the definitions. The
# case commands_reference fails when the file is out of date.
add_custom_target(docs-commands
    COMMAND sh -c "\"$<TARGET_FILE:fyai>\" help --markdown > \"${CMAKE_CURRENT_SOURCE_DIR}/doc/commands.md\""
    DEPENDS fyai
    COMMENT "Writing doc/commands.md"
    VERBATIM)

# Record the README demos (doc/demos) against the mock provider into
# doc/img/demos: a cast and a GIF for each. The GIF needs agg. Not part of
# the default build: a demo runs for tens of seconds.
add_custom_target(demos
    COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/doc/demos/record.sh"
            -b "$<TARGET_FILE:fyai>"
    DEPENDS fyai
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
    COMMENT "Recording the demos into doc/img/demos"
    USES_TERMINAL
    VERBATIM)

# The C23 __isoc23_* redirect wrappers exist only so portable mostly-static
# glibc binaries do not require GLIBC_2.38; fully dynamic builds use the host
# glibc directly (and the interposers break ASAN's own interceptors).
if(FYAI_MOSTLY_STATIC)
    target_sources(fyai PRIVATE src/core/glibc_compat.c)
endif()
target_compile_options(fyai PRIVATE ${FYAI_C_DIALECT} ${FYAI_C_WARNINGS}
    ${ASAN_C_FLAGS})
target_link_libraries(fyai PRIVATE libfyaml::libfyaml ${FYAI_LIBFYMD4C_TARGET}
    ${FYAI_LIBFYPALETTE_TARGET}
    ${FYAI_LIBFYTIMUI_TARGET} ${FYAI_LIBFYMERMAID_TARGET} CURL::libcurl OpenSSL::SSL OpenSSL::Crypto
    ${FYAI_LIBFYVTERM_TARGET} ${ASAN_LINK_OPTS})
if(UNIX AND NOT APPLE)
    target_link_libraries(fyai PRIVATE util)
endif()
# Symbol names for backtrace(): export dynamic symbols on ELF linkers.
# Static links keep every symbol already, so only dynamic builds need it.
if(FYAI_HAVE_BACKTRACE AND CMAKE_SYSTEM_NAME STREQUAL "Linux" AND
   NOT FYAI_STATIC_DEPS)
    target_link_options(fyai PRIVATE -rdynamic)
endif()
if(FYAI_HAVE_BACKTRACE)
    target_compile_definitions(fyai PRIVATE HAVE_EXECINFO)
endif()
if(ENABLE_LIBSECRET)
    target_link_libraries(fyai PRIVATE PkgConfig::LIBSECRET)
    target_compile_definitions(fyai PRIVATE HAVE_LIBSECRET)
endif()
if(APPLE)
    target_link_libraries(fyai PRIVATE "-framework Security" "-framework CoreFoundation")
endif()
target_compile_definitions(fyai PRIVATE
    _GNU_SOURCE
    HAVE_CONFIG_H
    VERSION="${PROJECT_VERSION}"
    $<$<NOT:$<CONFIG:DEBUG>>:NDEBUG>
)
target_include_directories(fyai PRIVATE
    ${FYAI_SRC_DIRS}
    ${CMAKE_CURRENT_BINARY_DIR})

if(BUILD_TESTING)
    # The diagnostics test races raisers against each other to prove the
    # lock-free publish drops nothing.
    find_package(Threads REQUIRED)

    # Build all unit tests in one binary.
    #
    # Add a test function to a tests/fyai_*_test.c file. Add one
    # FYAI_TEST_ENTRY() line after the includes:
    #
    #     FYAI_TEST_ENTRY(suite, test_name, entry_function)
    #
    # CMake uses these entries to generate the registry and CTest tests.
    # Embed the recorded page sources that the page tests compare against.
    fyai_embed(FYAI_EMBEDDED_PAGE_GOLDEN embedded_page_golden.inc
        tests/data/page-source-golden.txt)

    # Embed the schema of the state of the page document for its test.
    fyai_embed(FYAI_EMBEDDED_PAGE_STATE_SCHEMA embedded_page_state_schema.inc
        data/page-state.schema.yaml)

    file(GLOB FYAI_TEST_SOURCES CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fyai_*_test.c")
    # The transport channels are message sockets that only Linux has.
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        set(FYAI_TEST_TRANSPORT_MOCK tests/fyai_transport_mock.c)
    else()
        list(FILTER FYAI_TEST_SOURCES EXCLUDE REGEX
            "/fyai_transport_(server_|client_|ctl_)?test\\.c$")
        set(FYAI_TEST_TRANSPORT_MOCK "")
    endif()
    set(FYAI_TESTS "")
    foreach(_test_source ${FYAI_TEST_SOURCES})
        file(STRINGS "${_test_source}" _test_entry_lines
            REGEX "^FYAI_TEST_ENTRY\\(")
        foreach(_line ${_test_entry_lines})
            # Parse each identifier separately.
            if(NOT _line MATCHES
                    "^FYAI_TEST_ENTRY\\([ \t]*([A-Za-z0-9_]+)")
                message(FATAL_ERROR
                    "malformed FYAI_TEST_ENTRY in ${_test_source}: ${_line}")
            endif()
            set(_suite "${CMAKE_MATCH_1}")
            string(REGEX REPLACE "^FYAI_TEST_ENTRY\\([ \t]*[A-Za-z0-9_]+[ \t]*,[ \t]*" "" _rest "${_line}")
            if(NOT _rest MATCHES "^([A-Za-z0-9_]+)")
                message(FATAL_ERROR
                    "malformed FYAI_TEST_ENTRY in ${_test_source}: ${_line}")
            endif()
            set(_name "${CMAKE_MATCH_1}")
            string(REGEX REPLACE "^[A-Za-z0-9_]+[ \t]*,[ \t]*" "" _rest "${_rest}")
            if(NOT _rest MATCHES "^([A-Za-z0-9_]+)[ \t]*\\)$")
                message(FATAL_ERROR
                    "malformed FYAI_TEST_ENTRY in ${_test_source}: ${_line}")
            endif()
            set(_entry "${CMAKE_MATCH_1}")
            list(APPEND FYAI_TESTS "${_suite}:${_name}:${_entry}")
        endforeach()
    endforeach()
    list(SORT FYAI_TESTS)

    # Generate the test registry.
    set(FYAI_TEST_REGISTER_C "${CMAKE_CURRENT_BINARY_DIR}/fyai_test_register.c")
    set(_reg "/* Generated by CMake from FYAI_TEST_ENTRY lines. Do not edit. */\n")
    string(APPEND _reg "#include \"fyai_test_registry.h\"\n\n")
    foreach(_t ${FYAI_TESTS})
        string(REPLACE ":" ";" _parts "${_t}")
        list(GET _parts 2 _entry)
        string(APPEND _reg "extern int ${_entry}(void);\n")
    endforeach()
    string(APPEND _reg "\nvoid fyai_test_register_all(void)\n{\n")
    foreach(_t ${FYAI_TESTS})
        string(REPLACE ":" ";" _parts "${_t}")
        list(GET _parts 0 _suite)
        list(GET _parts 1 _name)
        list(GET _parts 2 _entry)
        string(APPEND _reg
            "\tfyai_test_register(\"${_suite}\", \"${_name}\", ${_entry});\n")
    endforeach()
    string(APPEND _reg "}\n")
    file(WRITE "${FYAI_TEST_REGISTER_C}" "${_reg}")

    add_executable(fyai_test
        ${FYAI_SOURCES}
        ${FYAI_IMAGE_INCS}
        ${FYAI_TEST_SOURCES}
        tests/fyai_test_registry.c
        tests/fyai_test_scratch.c
        ${FYAI_TEST_TRANSPORT_MOCK}
        tests/fyai_test_main.c
        "${FYAI_TEST_REGISTER_C}"
    )
    if(FYAI_MOSTLY_STATIC)
        target_sources(fyai_test PRIVATE src/core/glibc_compat.c)
    endif()
    target_compile_options(fyai_test PRIVATE ${FYAI_C_DIALECT}
        ${FYAI_C_WARNINGS} ${ASAN_C_FLAGS})
    target_compile_definitions(fyai_test PRIVATE
        _GNU_SOURCE
        HAVE_CONFIG_H
        VERSION="${PROJECT_VERSION}"
    )
    target_include_directories(fyai_test PRIVATE
        ${FYAI_SRC_DIRS}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests
        ${CMAKE_CURRENT_BINARY_DIR})
    target_link_libraries(fyai_test PRIVATE libfyaml::libfyaml
        ${FYAI_LIBFYMD4C_TARGET} ${FYAI_LIBFYPALETTE_TARGET} ${FYAI_LIBFYTIMUI_TARGET}
        ${FYAI_LIBFYMERMAID_TARGET} CURL::libcurl
        OpenSSL::SSL OpenSSL::Crypto Threads::Threads ${FYAI_LIBFYVTERM_TARGET}
        ${ASAN_LINK_OPTS})
    if(FYAI_HAVE_BACKTRACE)
        target_compile_definitions(fyai_test PRIVATE HAVE_EXECINFO)
    endif()
    if(ENABLE_LIBSECRET)
        target_link_libraries(fyai_test PRIVATE PkgConfig::LIBSECRET)
        target_compile_definitions(fyai_test PRIVATE HAVE_LIBSECRET)
    endif()
    if(APPLE)
        target_link_libraries(fyai_test PRIVATE
            "-framework Security" "-framework CoreFoundation")
    endif()

    if(APPLE)
        add_executable(fyai_macos_sandbox_test
            tests/macos/sandbox_backend_test.c lib/libfysandbox/fyai_sandbox.c
            lib/libfysandbox/fyai_sandbox_macos.c)
        target_include_directories(fyai_macos_sandbox_test PRIVATE ${FYAI_SRC_DIRS})
        target_compile_options(fyai_macos_sandbox_test PRIVATE
            ${FYAI_C_DIALECT} ${FYAI_C_WARNINGS} ${ASAN_C_FLAGS})
        target_link_libraries(fyai_macos_sandbox_test PRIVATE ${ASAN_LINK_OPTS})
        add_test(NAME fyai/macos/sandbox COMMAND fyai_macos_sandbox_test)
    endif()

    # Tests that do not apply under Fil-C are registered and disabled, so a run
    # lists them. Each entry states its reason.
    include(CheckCSourceCompiles)
    check_c_source_compiles("
#ifndef __FILC__
#error not Fil-C
#endif
int main(void) { return 0; }
" FYAI_FILC)
    set(FYAI_FILC_DISABLED_UNIT
        # The crash handler is not installed: Fil-C refuses sigaltstack().
        crash/install
        crash/report
        # Fil-C keeps a local alive while a pointer to it exists, so no generic
        # dangles in a dead frame.
        stackcheck/run
    )

    # The functional cases that do not apply under Fil-C.
    set(FYAI_FILC_DISABLED_CASES
        # Absolute limits in milliseconds, tuned for native speed.
        ui_agents_mixed
        ui_bang_user_owned
        # Valgrind cannot run a Fil-C program.
        vg_shell_interrupt
    )

    # Every deadline in the suite is multiplied by this. A sanitized build, or
    # a suite run with many jobs at once, takes several times as long for the
    # same work, and a case that waits for output must wait that much longer
    # rather than report a failure that says nothing about the code. The cases,
    # the PTY drivers, and the CTest budget all read it. A run raises it
    # without reconfiguring by exporting FYAI_TIMEOUT_SCALE, which the cases
    # prefer to this default; the CTest budget takes `ctest --timeout`.
    if(HAVE_ASAN)
        set(FYAI_TIMEOUT_SCALE_DEFAULT 3)
    else()
        set(FYAI_TIMEOUT_SCALE_DEFAULT 1)
    endif()
    set(FYAI_TIMEOUT_SCALE ${FYAI_TIMEOUT_SCALE_DEFAULT} CACHE STRING
        "Multiplier for every test deadline (integer, 1 or more)")

    # Add one CTest test for each registry entry. Each runs through
    # tests/unit_run.sh so that a run can put FYAI_VALGRIND in front of the
    # binary, the same variable the functional cases take.
    foreach(_t ${FYAI_TESTS})
        string(REPLACE ":" ";" _parts "${_t}")
        list(GET _parts 0 _suite)
        list(GET _parts 1 _name)
        # A sanitizer takes over the end of a process that crashes, so the
        # report of a crash is not tested under ASAN.
        if(ENABLE_ASAN AND "${_suite}/${_name}" STREQUAL "crash/report")
            continue()
        endif()
        add_test(NAME fyai/unit/${_suite}/${_name}
            COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tests/unit_run.sh
                $<TARGET_FILE:fyai_test> ${_suite}/${_name})
        # A hung test must not hold a job slot for the CTest default of
        # 1500 s. The limit is above the 120 s wait bound inside the tests.
        math(EXPR unit_timeout "180 * ${FYAI_TIMEOUT_SCALE}")
        set_tests_properties(fyai/unit/${_suite}/${_name} PROPERTIES
            TIMEOUT ${unit_timeout})
        if(FYAI_FILC AND "${_suite}/${_name}" IN_LIST FYAI_FILC_DISABLED_UNIT)
            set_tests_properties(fyai/unit/${_suite}/${_name} PROPERTIES DISABLED TRUE)
        endif()
    endforeach()
    # The native view test runs the view commands of the fyai binary.
    set_tests_properties(fyai/unit/view/native_commands PROPERTIES
        ENVIRONMENT "FYAI_BIN=$<TARGET_FILE:fyai>"
        FIXTURES_REQUIRED fyai_binary)

    # Functional cases: each script drives the real fyai binary against the
    # scenario-driven mock provider (fyai __mock-server) in a
    # hermetic sandbox (private HOME/XDG_*, localhost only).
    find_package(Python3 COMPONENTS Interpreter REQUIRED)

    # Explicit external compatibility gate; it downloads a pinned upstream kit.
    add_custom_target(acp-testsuite
        COMMAND ${CMAKE_COMMAND} -E env
            FYAI_BIN=$<TARGET_FILE:fyai>
            PYTHON=${Python3_EXECUTABLE}
            bash ${CMAKE_CURRENT_SOURCE_DIR}/tests/acp_testsuite.sh
                $<TARGET_FILE:fyai> ${CMAKE_CURRENT_BINARY_DIR}
        DEPENDS fyai
        USES_TERMINAL)

    # The end-to-end suite of the Claude Agent SDK for Python with fyai as its
    # CLI. It downloads the pinned SDK and calls a real model, so it costs money.
    add_custom_target(claude-agent-sdk-testsuite
        COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tests/claude_sdk_testsuite.sh
                $<TARGET_FILE:fyai> ${CMAKE_CURRENT_BINARY_DIR}
        DEPENDS fyai
        USES_TERMINAL)

    # One preflight test reports a missing binary. Without it an incomplete
    # build produces the same "FYAI_BIN not executable" failure once per case,
    # and the build failure behind them is lost in the list.
    add_test(NAME fyai/preflight
        COMMAND ${CMAKE_COMMAND} -E true)
    set_tests_properties(fyai/preflight PROPERTIES
        FIXTURES_SETUP fyai_binary
        REQUIRED_FILES $<TARGET_FILE:fyai>)

    # Cases that need more wall clock than the common budget.
    set(FYAI_CASE_TIMEOUT_tool_terminate 120)
    set(FYAI_CASE_TIMEOUT_nightly_mcp_sse_flood 240)
    set(FYAI_CASE_TIMEOUT_tool_timeout 120)
    set(FYAI_CASE_TIMEOUT_ui_page_layouts 240)
    set(FYAI_CASE_TIMEOUT_perf_pathological 300)
    # The transport cases wait on states with generous failure bounds: a slow
    # runner can stall for minutes, and a pass does not wait for the bound.
    set(FYAI_CASE_TIMEOUT_transport_verb 300)
    set(FYAI_CASE_TIMEOUT_transport_bootstrap 300)
    set(FYAI_CASE_TIMEOUT_transport_persona 300)
    set(FYAI_CASE_TIMEOUT_transport_reload 300)
    set(FYAI_CASE_TIMEOUT_transport_indicator 300)
    set(FYAI_CASE_TIMEOUT_transport_indicator_pty 300)

    if(FYAI_MCP_CONFORMANCE)
        find_program(FYAI_NODE NAMES node
            DOC "A node of version 22 or later, for the MCP conformance suite")
        set(conformance_env
            "FYAI_BIN=$<TARGET_FILE:fyai>;NODE=${FYAI_NODE};CONFORMANCE_DIR=${CMAKE_BINARY_DIR}/mcp-conformance;FYAI_TIMEOUT_SCALE_DEFAULT=${FYAI_TIMEOUT_SCALE}")
        foreach(conformance_case install 2025-03-26 2025-06-18 2025-11-25
                2026-07-28 extensions)
            set(conformance_name fyai/mcp_conformance/${conformance_case})
            add_test(NAME ${conformance_name} COMMAND bash
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/conformance/run.sh
                ${conformance_case})
            math(EXPR conformance_timeout "300 * ${FYAI_TIMEOUT_SCALE}")
            set_tests_properties(${conformance_name} PROPERTIES
                TIMEOUT ${conformance_timeout}
                SKIP_RETURN_CODE 77
                LABELS conformance
                ENVIRONMENT "${conformance_env}")
            if(conformance_case STREQUAL "install")
                set_tests_properties(${conformance_name} PROPERTIES
                    FIXTURES_SETUP mcp_conformance)
            else()
                set_tests_properties(${conformance_name} PROPERTIES
                    FIXTURES_REQUIRED "fyai_binary;mcp_conformance")
            endif()
        endforeach()
    endif()

    file(GLOB FYAI_TEST_CASES ${CMAKE_CURRENT_SOURCE_DIR}/tests/cases/*.sh)
    foreach(case_script ${FYAI_TEST_CASES})
        get_filename_component(case_name ${case_script} NAME_WE)
        set(case_timeout 60)
        if(DEFINED FYAI_CASE_TIMEOUT_${case_name})
            set(case_timeout ${FYAI_CASE_TIMEOUT_${case_name}})
        endif()
        math(EXPR case_timeout "${case_timeout} * ${FYAI_TIMEOUT_SCALE}")
        add_test(NAME fyai/case_${case_name} COMMAND bash ${case_script})
        if(FYAI_FILC AND "${case_name}" IN_LIST FYAI_FILC_DISABLED_CASES)
            set_tests_properties(fyai/case_${case_name} PROPERTIES DISABLED TRUE)
        endif()
        set_tests_properties(fyai/case_${case_name} PROPERTIES
            TIMEOUT ${case_timeout}
            SKIP_RETURN_CODE 77
            FIXTURES_REQUIRED fyai_binary
            ENVIRONMENT "FYAI_BIN=$<TARGET_FILE:fyai>;PYTHON=${Python3_EXECUTABLE};TESTS_DIR=${CMAKE_CURRENT_SOURCE_DIR}/tests;FYAI_ASAN=${HAVE_ASAN};FYAI_TIMEOUT_SCALE_DEFAULT=${FYAI_TIMEOUT_SCALE}"
        )
        # Only the PTY cases that have actually starved each other on
        # slow runners take the lock: interactive turn legs, live
        # resizes, tool interrupts, and termination. The rest assert
        # through polled needles with room in their budgets, so they run
        # free. Grow this list from failure evidence, not suspicion.
        if(case_name MATCHES "^(ui_interactive|ui_pattern_tty_resize|ui_curses_tty_resize|ui_bang_resize|ui_bang_multi_resize|ui_idle_resize_repaint|ui_band_resize_width|ui_reflow_width|term|shell_tty_resize|ui_tool_interrupt|ui_tool_interrupt_ctrl_c|ui_native_shell_interrupt|ui_mcp_stdio_interrupt|tool_terminate|tool_timeout)$")
            set_tests_properties(fyai/case_${case_name} PROPERTIES
                RESOURCE_LOCK fyai_pty)
        endif()
        # Valgrind cases are nightly-only: memcheck multiplies startup
        # by an order of magnitude and proves nothing per push that
        # ASAN does not already cover. Cases that move large volumes
        # (prefix nightly_) are too slow for every push. CI excludes
        # this label by default; the nightly leg runs it explicitly.
        if(case_name MATCHES "^(vg|nightly)_")
            set_tests_properties(fyai/case_${case_name} PROPERTIES
                LABELS nightly)
        endif()
    endforeach()

    # One component owns every byte the user sees: no direct stdout/stderr
    # write outside the sink, except the files tests/sink-only-allow.txt
    # explains.
    add_test(NAME fyai/sink_only
        COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tests/sink-only.sh
                ${CMAKE_CURRENT_SOURCE_DIR})

    # A component uses only the groups that tests/lib-groups.txt gives it. The
    # list of known edges is that of a Linux build; Fil-C renames symbols.
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT FYAI_STATIC_DEPS AND
       NOT FYAI_FILC)
        string(REPLACE ";" "\n" _fyai_source_list "${FYAI_SOURCES};src/core/main.c")
        file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/fyai_sources.txt"
            "${_fyai_source_list}\n")
        add_test(NAME fyai/lib_edges
            COMMAND ${Python3_EXECUTABLE} -I
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/lib-edges.py
                --source ${CMAKE_CURRENT_SOURCE_DIR}
                --objects ${CMAKE_CURRENT_BINARY_DIR}/CMakeFiles/fyai.dir
                --sources ${CMAKE_CURRENT_BINARY_DIR}/fyai_sources.txt
                --nm ${CMAKE_NM})
        set_tests_properties(fyai/lib_edges PROPERTIES
            FIXTURES_REQUIRED fyai_binary)
    endif()

    # An object reads the context that it stands on through its accessor.
    add_test(NAME fyai/ctx_accessor
        COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tests/ctx-accessor.sh
                ${CMAKE_CURRENT_SOURCE_DIR})

    # Static checks over the case scripts: comments inside a continued
    # statement silently drop driver variables, and a misspelled AFTER
    # step fails only after the session budget. Catch both at build time.
    add_test(NAME fyai/case_lint
        COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tests/case-lint.sh)
    set_tests_properties(fyai/case_lint PROPERTIES
        FIXTURES_REQUIRED fyai_binary)

    add_test(NAME fyai/cli_dump_conflicting_selectors
        COMMAND fyai dump --first 1 --last 1)
    set_tests_properties(fyai/cli_dump_conflicting_selectors PROPERTIES
        WILL_FAIL TRUE)
    add_test(NAME fyai/cli_history_invalid_range
        COMMAND fyai history --range invalid)
    set_tests_properties(fyai/cli_history_invalid_range PROPERTIES
        WILL_FAIL TRUE)
    add_test(NAME fyai/cli_invalid_option
        COMMAND fyai --invalid-option)
    set_tests_properties(fyai/cli_invalid_option PROPERTIES
        WILL_FAIL TRUE)

    add_custom_target(parallel-test
        COMMAND ${CMAKE_CTEST_COMMAND} -j ${NUM_PROCS} --output-on-failure
        COMMENT "Running test suite in parallel using ${NUM_PROCS} CPU cores..."
        USES_TERMINAL)
    # Build test executables before running CTest.
    add_dependencies(parallel-test fyai fyai_test)
endif()

if(FYAI_STATIC)
    target_link_options(fyai PRIVATE -static)
endif()

# Installation (optional)
install(TARGETS
    ${FYAI_PROGRAMS}
    RUNTIME DESTINATION bin/
)

# Install sample files
install(FILES
    README.md
    config.yaml.sample
    DESTINATION share/doc/fyai
)

# The Python client library of event generators (doc/event-attach-sdd.md)
install(FILES python/fyai_source.py DESTINATION share/fyai/python)

# tags and cscope support
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/tags.cmake)

# Static and Fil-C builds through the scripts, with and without debug info
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/scripts.cmake)

# The web page and the desktop app: targets only, unless FYAI_WEB is ON
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/web.cmake)

# Show configuration info
message(STATUS "fyai configuration:")
message(STATUS "VERSION:               ${PROJECT_VERSION}")
message(STATUS "MAJOR.MINOR:           ${VERSION_MAJOR}.${VERSION_MINOR}")
message(STATUS "PATCH:                 ${VERSION_PATCH}")
message(STATUS "EXTRA:                 ${VERSION_EXTRA}")
message(STATUS "Build system:          ${CMAKE_HOST_SYSTEM_NAME} ${CMAKE_HOST_SYSTEM_PROCESSOR}")
message(STATUS "Target system:         ${CMAKE_SYSTEM_NAME} ${CMAKE_SYSTEM_PROCESSOR}")
message(STATUS "C compiler:            ${CMAKE_C_COMPILER}")
message(STATUS "Build type:            ${CMAKE_BUILD_TYPE}")
message(STATUS "HAVE_ASAN:             ${HAVE_ASAN}")
message(STATUS "FYAI_MOSTLY_STATIC:    ${FYAI_MOSTLY_STATIC}")
message(STATUS "ENABLE_LIBSECRET:      ${ENABLE_LIBSECRET}")
message(STATUS "FYAI_STATIC:           ${FYAI_STATIC}")
message(STATUS "FYAI_MUSL_STATIC:      ${FYAI_MUSL_STATIC}")
message(STATUS "FYAI_WEB:              ${FYAI_WEB}")
