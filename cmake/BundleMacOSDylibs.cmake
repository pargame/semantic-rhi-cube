# Install-time helper: makes a macOS .app self-contained.
# Copies non-system libSDL3*.dylib into Contents/Frameworks, rewrites the
# executable's load path to @executable_path/../Frameworks, then ad-hoc signs.
# Required variables: APP_BUNDLE (absolute path to .app), EXE_NAME.

if(NOT APP_BUNDLE OR NOT EXISTS "${APP_BUNDLE}")
    message(FATAL_ERROR "BundleMacOSDylibs: APP_BUNDLE not found: ${APP_BUNDLE}")
endif()

set(_exe "${APP_BUNDLE}/Contents/MacOS/${EXE_NAME}")
set(_fw  "${APP_BUNDLE}/Contents/Frameworks")
file(MAKE_DIRECTORY "${_fw}")

execute_process(COMMAND otool -L "${_exe}" OUTPUT_VARIABLE _deps COMMAND_ERROR_IS_FATAL ANY)
string(REPLACE "\n" ";" _lines "${_deps}")

set(_bundled 0)
foreach(_line IN LISTS _lines)
    if(NOT _line MATCHES "^[ \t]+([^ \t].*libSDL3[^/ ]*\\.dylib) \\(")
        continue()
    endif()
    set(_ref "${CMAKE_MATCH_1}")
    get_filename_component(_name "${_ref}" NAME)
    if(_ref MATCHES "^@executable_path/\\.\\./Frameworks/")
        set(_bundled 1)
        continue()
    endif()

    set(_src "${_ref}")
    if(_ref MATCHES "^@rpath/(.*)$")
        set(_src "")
        foreach(_dir IN LISTS SEARCH_DIRS)
            if(EXISTS "${_dir}/${CMAKE_MATCH_1}")
                set(_src "${_dir}/${CMAKE_MATCH_1}")
                break()
            endif()
        endforeach()
        if(NOT _src)
            message(FATAL_ERROR "BundleMacOSDylibs: cannot resolve ${_ref} (SEARCH_DIRS=${SEARCH_DIRS})")
        endif()
    endif()
    file(REAL_PATH "${_src}" _real)

    message(STATUS "Bundling ${_real} -> Contents/Frameworks/${_name}")
    file(COPY_FILE "${_real}" "${_fw}/${_name}" ONLY_IF_DIFFERENT)
    file(CHMOD "${_fw}/${_name}" PERMISSIONS OWNER_READ OWNER_WRITE GROUP_READ WORLD_READ)
    execute_process(COMMAND install_name_tool -id "@rpath/${_name}" "${_fw}/${_name}" COMMAND_ERROR_IS_FATAL ANY)
    execute_process(COMMAND install_name_tool -change "${_ref}" "@executable_path/../Frameworks/${_name}" "${_exe}"
                    COMMAND_ERROR_IS_FATAL ANY)
    set(_bundled 1)
endforeach()

if(NOT _bundled)
    message(STATUS "BundleMacOSDylibs: no shared libSDL3 dependency found (static link?)")
endif()

# Drop build-tree rpaths so the bundle never silently falls back to the build machine.
execute_process(COMMAND otool -l "${_exe}" OUTPUT_VARIABLE _loadcmds)
string(REGEX MATCHALL "path ([^ \n]+) \\(offset" _rpaths "${_loadcmds}")
foreach(_rp IN LISTS _rpaths)
    string(REGEX REPLACE "path ([^ \n]+) \\(offset" "\\1" _rp "${_rp}")
    if(NOT _rp MATCHES "^@")
        execute_process(COMMAND install_name_tool -delete_rpath "${_rp}" "${_exe}")
    endif()
endforeach()

execute_process(COMMAND codesign --force --deep --sign - "${APP_BUNDLE}" COMMAND_ERROR_IS_FATAL ANY)
message(STATUS "Ad-hoc signed ${APP_BUNDLE}")
