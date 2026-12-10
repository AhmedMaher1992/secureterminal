# Version information (Phase 11). Expects PROJECT_VERSION and ST_VERSION_FULL (top-level CMakeLists.txt).
#
# ST_BUILD_COMMIT: the commit the tree was configured from ("unknown" without git), plus "-modified" when tracked files
# had uncommitted changes. It is read at configure time; tools/release.ps1 always configures a fresh build directory.
# The version header and securet-version.json are generated in the build directory, never in the source tree.

set(ST_BUILD_COMMIT "unknown")
find_package(Git QUIET)
if(GIT_FOUND AND EXISTS "${PROJECT_SOURCE_DIR}/.git")
    execute_process(COMMAND "${GIT_EXECUTABLE}" rev-parse --short=12 HEAD
                    WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}" OUTPUT_VARIABLE _st_commit
                    RESULT_VARIABLE _st_commit_rc OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
    if(_st_commit_rc EQUAL 0 AND _st_commit)
        set(ST_BUILD_COMMIT "${_st_commit}")
        execute_process(COMMAND "${GIT_EXECUTABLE}" diff-index --quiet HEAD --
                        WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}" RESULT_VARIABLE _st_dirty ERROR_QUIET)
        if(NOT _st_dirty EQUAL 0)
            string(APPEND ST_BUILD_COMMIT "-modified")
        endif()
    endif()
endif()

# Four numbers for the Windows version resource and the manifest; the pre-release label is a resource flag and part of
# the version strings only.
set(ST_VERSION_MAJOR ${PROJECT_VERSION_MAJOR})
set(ST_VERSION_MINOR ${PROJECT_VERSION_MINOR})
set(ST_VERSION_PATCH ${PROJECT_VERSION_PATCH})
set(ST_VERSION_BUILD 0)
set(ST_VERSION_FILE "${ST_VERSION_MAJOR}.${ST_VERSION_MINOR}.${ST_VERSION_PATCH}.${ST_VERSION_BUILD}")
if(ST_VERSION_PRERELEASE)
    set(ST_VERSION_FLAGS "VS_FF_PRERELEASE")
else()
    set(ST_VERSION_FLAGS "0x0L")
endif()

set(ST_GENERATED_DIR "${CMAKE_BINARY_DIR}/generated")
configure_file("${PROJECT_SOURCE_DIR}/src/app/Version.h.in" "${ST_GENERATED_DIR}/app/Version.h" @ONLY)
file(WRITE "${CMAKE_BINARY_DIR}/securet-version.json"
     "{\"version\": \"${ST_VERSION_FULL}\", \"numeric\": \"${PROJECT_VERSION}\", \"file\": \"${ST_VERSION_FILE}\", "
     "\"prerelease\": \"${ST_VERSION_PRERELEASE}\", \"commit\": \"${ST_BUILD_COMMIT}\"}\n")
message(STATUS "SecureTerminal ${ST_VERSION_FULL} (commit ${ST_BUILD_COMMIT})")
