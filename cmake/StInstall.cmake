# Install tree (Phase 11 part 4): only what securet.exe needs at run time, nothing else (no .lib, no tests, no
# vc_redist installer, no Qt modules or plugins the application does not load). Layout (all relative to the prefix):
#
#   securet.exe, ssh.dll, Qt6Core.dll, Qt6Gui.dll, Qt6Widgets.dll, the MSVC runtime DLLs (app-local)
#   platforms/qwindows.dll, styles/qmodernwindowsstyle.dll
#   LICENSE.txt, THIRD-PARTY-NOTICES.txt, SECURITY.md, CHANGELOG.md, docs/user/ (user guide)
#
# The list is checked by tools/check-install.ps1 (dumpbin dependencies) and by running securet --smoke-test from the
# installed folder with PATH reduced to System32 (docs/phase11-report.md, Part 4).

set(ST_INSTALL_COMPONENT Runtime)

install(TARGETS securet RUNTIME DESTINATION . COMPONENT ${ST_INSTALL_COMPONENT})

# Qt: the three modules securet links and the two plugins Qt loads on Windows (platform integration, widget style).
install(FILES $<TARGET_FILE:Qt6::Core> $<TARGET_FILE:Qt6::Gui> $<TARGET_FILE:Qt6::Widgets>
        DESTINATION . COMPONENT ${ST_INSTALL_COMPONENT})
install(FILES $<TARGET_FILE:Qt6::QWindowsIntegrationPlugin> DESTINATION platforms COMPONENT ${ST_INSTALL_COMPONENT})
if(TARGET Qt6::QModernWindowsStylePlugin)
    install(FILES $<TARGET_FILE:Qt6::QModernWindowsStylePlugin> DESTINATION styles COMPONENT ${ST_INSTALL_COMPONENT})
endif()

if(ST_HAVE_SSH)
    install(FILES $<TARGET_FILE:ssh> DESTINATION . COMPONENT ${ST_INSTALL_COMPONENT})
endif()

# MSVC runtime as app-local DLLs (instead of running vc_redist.x64.exe): exactly the ones the binaries above import.
# The universal CRT (api-ms-win-crt-*) is part of Windows 10 and 11 and is not shipped.
if(MSVC)
    set(ST_MSVC_REDIST_DIR "" CACHE PATH "Folder with the MSVC runtime DLLs (Microsoft.VC143.CRT); found from the compiler when empty")
    set(_st_crt_dir "${ST_MSVC_REDIST_DIR}")
    if(NOT _st_crt_dir)
        # <VS>/VC/Tools/MSVC/<ver>/bin/Hostx64/x64/cl.exe -> <VS>/VC/Redist/MSVC/<redist ver>/x64/Microsoft.VC143.CRT
        get_filename_component(_st_vc_dir "${CMAKE_CXX_COMPILER}" DIRECTORY)
        get_filename_component(_st_vc_dir "${_st_vc_dir}/../../../../../.." ABSOLUTE)
        file(GLOB _st_crt_dirs LIST_DIRECTORIES true "${_st_vc_dir}/Redist/MSVC/*/x64/Microsoft.VC143.CRT")
        list(SORT _st_crt_dirs COMPARE NATURAL ORDER DESCENDING)
        list(GET _st_crt_dirs 0 _st_crt_dir)
    endif()
    set(ST_MSVC_RUNTIME_DLLS msvcp140.dll msvcp140_1.dll msvcp140_2.dll msvcp140_atomic_wait.dll vcruntime140.dll vcruntime140_1.dll)
    set(_st_crt_files "")
    foreach(_dll IN LISTS ST_MSVC_RUNTIME_DLLS)
        if(NOT EXISTS "${_st_crt_dir}/${_dll}")
            message(FATAL_ERROR "MSVC runtime ${_dll} not found in '${_st_crt_dir}' (set ST_MSVC_REDIST_DIR)")
        endif()
        list(APPEND _st_crt_files "${_st_crt_dir}/${_dll}")
    endforeach()
    install(FILES ${_st_crt_files} DESTINATION . COMPONENT ${ST_INSTALL_COMPONENT})
    message(STATUS "MSVC runtime for the install tree: ${_st_crt_dir}")
endif()

install(FILES "${PROJECT_SOURCE_DIR}/LICENSE" DESTINATION . RENAME LICENSE.txt COMPONENT ${ST_INSTALL_COMPONENT})
install(FILES "${PROJECT_SOURCE_DIR}/THIRD-PARTY-NOTICES.txt" DESTINATION . COMPONENT ${ST_INSTALL_COMPONENT})
# Documentation, laid out as in the repository (SECURITY.md and CHANGELOG.md at the top, the user guide in docs/user)
# so that relative links work in both places. The mapping (source file -> installed path) is also written to st-installed-docs.txt, which
# test_user_docs reads to check that every relative link resolves inside the installed tree (Phase 12).
set(_st_docs "")
file(GLOB _st_user_docs RELATIVE "${PROJECT_SOURCE_DIR}" "${PROJECT_SOURCE_DIR}/docs/user/*.md")
foreach(_doc IN LISTS _st_user_docs)
    get_filename_component(_name "${_doc}" NAME)
    list(APPEND _st_docs "${_doc}|docs/user/${_name}")
endforeach()
foreach(_doc SECURITY.md CHANGELOG.md)
    if(EXISTS "${PROJECT_SOURCE_DIR}/${_doc}")
        list(APPEND _st_docs "${_doc}|${_doc}")
    endif()
endforeach()
set(_st_docs_list "")
foreach(_pair IN LISTS _st_docs)
    string(REPLACE "|" ";" _parts "${_pair}")
    list(GET _parts 0 _src)
    list(GET _parts 1 _dst)
    get_filename_component(_dst_dir "${_dst}" DIRECTORY)
    get_filename_component(_dst_name "${_dst}" NAME)
    if(_dst_dir STREQUAL "")
        set(_dst_dir .)
    endif()
    install(FILES "${PROJECT_SOURCE_DIR}/${_src}" DESTINATION "${_dst_dir}" RENAME "${_dst_name}" COMPONENT ${ST_INSTALL_COMPONENT})
    string(APPEND _st_docs_list "${_src}|${_dst}\n")
endforeach()
file(WRITE "${CMAKE_BINARY_DIR}/st-installed-docs.txt" "${_st_docs_list}")

# Portable ZIP (CPack): the same tree in one archive. The MSI is built by tools/release.ps1 with WiX from the staged tree.
set(CPACK_PACKAGE_NAME "SecureTerminal")
set(CPACK_PACKAGE_VENDOR "SecureTerminal contributors")
set(CPACK_PACKAGE_VERSION "${ST_VERSION_FULL}")
set(CPACK_GENERATOR "ZIP")
set(CPACK_PACKAGE_FILE_NAME "SecureTerminal-${ST_VERSION_FULL}-win64-portable")
set(CPACK_INCLUDE_TOPLEVEL_DIRECTORY ON)
set(CPACK_PACKAGE_DIRECTORY "${CMAKE_BINARY_DIR}/packages")
set(CPACK_COMPONENTS_ALL ${ST_INSTALL_COMPONENT})
set(CPACK_ARCHIVE_COMPONENT_INSTALL OFF)
set(CPACK_STRIP_FILES OFF)
include(CPack)
