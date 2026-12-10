cmake_minimum_required(VERSION 3.25)

project(SecureTerminal
    VERSION 1.0.0
    DESCRIPTION "Native high-performance terminal and SSH client"
    LANGUAGES C CXX)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")

# The one version number (Phase 11): PROJECT_VERSION plus an optional pre-release label. It feeds the Windows version
# resource, the manifest, --version, About, the installer and the SBOM (all read it from here or from
# ${CMAKE_BINARY_DIR}/securet-version.json, which is written below).
set(ST_VERSION_PRERELEASE "rc1")
if(ST_VERSION_PRERELEASE)
    set(ST_VERSION_FULL "${PROJECT_VERSION}-${ST_VERSION_PRERELEASE}")
else()
    set(ST_VERSION_FULL "${PROJECT_VERSION}")
endif()
include(StVersion)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(ST_BUILD_TESTS "Build unit tests" ON)
option(ST_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" OFF)
option(ST_ENABLE_ASAN "Enable AddressSanitizer (MSVC, GCC, Clang)" OFF)
option(ST_ENABLE_UBSAN "Enable UndefinedBehaviorSanitizer (GCC, Clang)" OFF)
option(ST_ENABLE_LIBFUZZER "Build the libFuzzer parser target (Clang only)" OFF)
option(ST_ENABLE_MSVC_FUZZER "Build the Phase 10 protocol fuzzers with MSVC /fsanitize=fuzzer (coverage-guided)" OFF)
option(ST_ENABLE_SSH "Build the SSH transport (needs libssh >= 0.11 built with mbedTLS or OpenSSL)" ON)
option(ST_BUILD_PUBLIC_SSH_SMOKE "Build the opt-in smoke test for public SSH/SFTP test servers" OFF)

include(StCompilerSettings)

find_package(Qt6 6.5 REQUIRED COMPONENTS Core Gui Widgets)
set(CMAKE_AUTOMOC ON)

# libssh is optional: without it the app builds and runs with local shells only.
set(ST_HAVE_SSH OFF)
if(ST_ENABLE_SSH)
    find_package(libssh 0.11 CONFIG QUIET)
    if(libssh_FOUND)
        set(ST_HAVE_SSH ON)
        message(STATUS "SSH transport enabled (libssh ${libssh_VERSION})")
    else()
        message(WARNING "libssh not found (set CMAKE_PREFIX_PATH or LIBSSH_ROOT); building without the SSH transport")
    endif()
endif()

add_subdirectory(third_party/sqlite)
add_subdirectory(src)
include(StInstall)  # Phase 11: install tree and portable ZIP

if(ST_BUILD_TESTS)
    find_package(Qt6 6.5 REQUIRED COMPONENTS Test)
    enable_testing()
    add_subdirectory(tests)
endif()
