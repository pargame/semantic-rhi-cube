cmake_minimum_required(VERSION 3.22)

project(SemanticRhiCube VERSION 0.1.0 LANGUAGES CXX)

if(APPLE)
    enable_language(OBJCXX)
endif()

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_compile_options($<$<CXX_COMPILER_ID:MSVC>:/utf-8>)

include(FetchContent)

# 1. SDL3 (prefer locally installed package, fallback to FetchContent)
find_package(SDL3 QUIET)
if(NOT SDL3_FOUND)
    set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
    set(SDL_TESTS OFF CACHE BOOL "" FORCE)
    set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(
        SDL3
        GIT_REPOSITORY https://github.com/libsdl-org/SDL.git
        GIT_TAG        release-3.2.8
        GIT_SHALLOW    TRUE
    )
    FetchContent_MakeAvailable(SDL3)
endif()

# 2. Dear ImGui (pinned stable release)
FetchContent_Declare(
    imgui
    GIT_REPOSITORY https://github.com/ocornut/imgui.git
    GIT_TAG        v1.91.8
    GIT_SHALLOW    TRUE
)
FetchContent_MakeAvailable(imgui)

# 3. Backend selection
option(ENABLE_METAL  "Enable Metal RHI backend (macOS)"                ${APPLE})
if(APPLE)
    set(DEFAULT_VULKAN OFF)
else()
    set(DEFAULT_VULKAN ON)
endif()
option(ENABLE_VULKAN "Enable Vulkan RHI backend (Windows/Linux/macOS)" ${DEFAULT_VULKAN})
option(ENABLE_DX12   "Enable Direct3D 12 RHI backend (Windows)"        ${WIN32})

# ImGui static library
set(IMGUI_SOURCES
    ${imgui_SOURCE_DIR}/imgui.cpp
    ${imgui_SOURCE_DIR}/imgui_draw.cpp
    ${imgui_SOURCE_DIR}/imgui_tables.cpp
    ${imgui_SOURCE_DIR}/imgui_widgets.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_sdl3.cpp
)

if(ENABLE_METAL AND APPLE)
    list(APPEND IMGUI_SOURCES ${imgui_SOURCE_DIR}/backends/imgui_impl_metal.mm)
endif()
if(ENABLE_VULKAN)
    list(APPEND IMGUI_SOURCES ${imgui_SOURCE_DIR}/backends/imgui_impl_vulkan.cpp)
endif()
if(ENABLE_DX12 AND WIN32)
    list(APPEND IMGUI_SOURCES ${imgui_SOURCE_DIR}/backends/imgui_impl_dx12.cpp)
endif()

add_library(imgui_lib STATIC ${IMGUI_SOURCES})
target_include_directories(imgui_lib SYSTEM PUBLIC
    ${imgui_SOURCE_DIR}
    ${imgui_SOURCE_DIR}/backends
)
target_link_libraries(imgui_lib PUBLIC SDL3::SDL3)

if(ENABLE_METAL AND APPLE)
    target_compile_options(imgui_lib PRIVATE $<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc>)
endif()

# Main executable
set(APP_SOURCES
    src/main.cpp
)

if(ENABLE_METAL AND APPLE)
    list(APPEND APP_SOURCES backends/metal/MetalRhi.mm)
endif()

if(ENABLE_VULKAN)
    find_package(Vulkan REQUIRED)
    target_link_libraries(imgui_lib PUBLIC Vulkan::Vulkan)
    list(APPEND APP_SOURCES backends/vulkan/VulkanRhi.cpp)
endif()

if(ENABLE_DX12 AND WIN32)
    list(APPEND APP_SOURCES backends/dx12/Dx12Rhi.cpp)
endif()

set(APP_ASSETS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/assets")
set(APP_PLATFORM_DIR "${CMAKE_CURRENT_SOURCE_DIR}/platform")

if(WIN32)
    set(APP_ICON_ICO "${APP_ASSETS_DIR}/icon.ico")
    configure_file("${APP_PLATFORM_DIR}/windows/app.rc.in" "${CMAKE_BINARY_DIR}/app.rc" @ONLY)
    list(APPEND APP_SOURCES "${CMAKE_BINARY_DIR}/app.rc")
elseif(APPLE)
    set(APP_ICON_ICNS "${APP_ASSETS_DIR}/icon.icns")
    set_source_files_properties("${APP_ICON_ICNS}" PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
    list(APPEND APP_SOURCES "${APP_ICON_ICNS}")
endif()

add_executable(semantic_rhi_cube ${APP_SOURCES})

# Double-click friendly targets: GUI subsystem on Windows (no console), .app bundle on macOS.
set_target_properties(semantic_rhi_cube PROPERTIES
    WIN32_EXECUTABLE TRUE
    MACOSX_BUNDLE TRUE
    MACOSX_BUNDLE_INFO_PLIST "${APP_PLATFORM_DIR}/macos/Info.plist.in"
    MACOSX_BUNDLE_BUNDLE_NAME "Semantic RHI Cube"
    MACOSX_BUNDLE_GUI_IDENTIFIER "io.github.pargame.SemanticRhiCube"
    MACOSX_BUNDLE_ICON_FILE "icon.icns"
    MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}"
    MACOSX_BUNDLE_BUNDLE_VERSION "${PROJECT_VERSION}"
    MACOSX_BUNDLE_COPYRIGHT "Copyright (c) pargame"
)
if(UNIX AND NOT APPLE)
    set_target_properties(semantic_rhi_cube PROPERTIES INSTALL_RPATH "$ORIGIN/lib")
endif()

target_include_directories(semantic_rhi_cube PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/metal
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/dx12
)

target_link_libraries(semantic_rhi_cube PRIVATE
    SDL3::SDL3
    imgui_lib
)

# Vulkan structs are value-initialized as {sType}, which -Wmissing-field-initializers flags on every call site.
if(MSVC)
    target_compile_options(semantic_rhi_cube PRIVATE /W4)
else()
    target_compile_options(semantic_rhi_cube PRIVATE -Wall -Wextra -Wpedantic -Wshadow -Wno-missing-field-initializers)
endif()

if(ENABLE_METAL AND APPLE)
    target_compile_definitions(semantic_rhi_cube PRIVATE RHI_ENABLE_METAL=1)
    target_compile_options(semantic_rhi_cube PRIVATE $<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc>)
    target_link_libraries(semantic_rhi_cube PRIVATE
        "-framework Metal"
        "-framework QuartzCore"
        "-framework Foundation"
        "-framework AppKit"
    )
endif()

if(ENABLE_VULKAN)
    target_compile_definitions(semantic_rhi_cube PRIVATE RHI_ENABLE_VULKAN=1)
    target_link_libraries(semantic_rhi_cube PRIVATE Vulkan::Vulkan)

    find_program(GLSLANG_VALIDATOR NAMES glslangValidator HINTS "$ENV{VULKAN_SDK}/Bin" "$ENV{VULKAN_SDK}/bin")
    find_program(GLSLC_COMPILER NAMES glslc HINTS "$ENV{VULKAN_SDK}/Bin" "$ENV{VULKAN_SDK}/bin")

    set(VK_SHADER_SRC "${CMAKE_CURRENT_SOURCE_DIR}/shaders/vulkan")
    set(VK_SHADER_OUT "${CMAKE_BINARY_DIR}/shaders")
    set(VK_SPV_FILES
        "${VK_SHADER_OUT}/scene.vert.spv"
        "${VK_SHADER_OUT}/scene.frag.spv"
        "${VK_SHADER_OUT}/post.vert.spv"
        "${VK_SHADER_OUT}/post.frag.spv"
    )

    foreach(SH scene.vert scene.frag post.vert post.frag)
        if(GLSLANG_VALIDATOR)
            add_custom_command(
                OUTPUT "${VK_SHADER_OUT}/${SH}.spv"
                COMMAND ${CMAKE_COMMAND} -E make_directory "${VK_SHADER_OUT}"
                COMMAND "${GLSLANG_VALIDATOR}" -V "${VK_SHADER_SRC}/${SH}" -o "${VK_SHADER_OUT}/${SH}.spv"
                DEPENDS "${VK_SHADER_SRC}/${SH}"
            )
        elseif(GLSLC_COMPILER)
            add_custom_command(
                OUTPUT "${VK_SHADER_OUT}/${SH}.spv"
                COMMAND ${CMAKE_COMMAND} -E make_directory "${VK_SHADER_OUT}"
                COMMAND "${GLSLC_COMPILER}" "${VK_SHADER_SRC}/${SH}" -o "${VK_SHADER_OUT}/${SH}.spv"
                DEPENDS "${VK_SHADER_SRC}/${SH}"
            )
        else()
            message(FATAL_ERROR "Neither glslangValidator nor glslc found for Vulkan shaders.")
        endif()
    endforeach()

    add_custom_target(vulkan_lab_shaders DEPENDS ${VK_SPV_FILES})
    add_dependencies(semantic_rhi_cube vulkan_lab_shaders)

    if(APPLE)
        set(VK_SHADER_RUNTIME_DIR "$<TARGET_BUNDLE_CONTENT_DIR:semantic_rhi_cube>/Resources/shaders")
    else()
        set(VK_SHADER_RUNTIME_DIR "$<TARGET_FILE_DIR:semantic_rhi_cube>/shaders")
    endif()
    add_custom_command(TARGET semantic_rhi_cube POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "${VK_SHADER_RUNTIME_DIR}"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${VK_SPV_FILES} "${VK_SHADER_RUNTIME_DIR}/"
    )
endif()

if(ENABLE_DX12 AND WIN32)
    target_compile_definitions(semantic_rhi_cube PRIVATE
        RHI_ENABLE_DX12=1
        WIN32_LEAN_AND_MEAN
        NOMINMAX
    )
    target_link_libraries(semantic_rhi_cube PRIVATE
        d3d12
        dxgi
        d3dcompiler
    )
endif()

if(WIN32)
    add_custom_command(TARGET semantic_rhi_cube POST_BUILD
        COMMAND "$<IF:$<BOOL:$<TARGET_RUNTIME_DLLS:semantic_rhi_cube>>,${CMAKE_COMMAND};-E;copy_if_different;$<TARGET_RUNTIME_DLLS:semantic_rhi_cube>;$<TARGET_FILE_DIR:semantic_rhi_cube>,${CMAKE_COMMAND};-E;true>"
        COMMAND_EXPAND_LISTS
    )
endif()

# Install / packaging layout (cmake --install build --prefix <dir>)
if(APPLE)
    install(TARGETS semantic_rhi_cube BUNDLE DESTINATION .)
    if(TARGET SDL3::SDL3-shared)
        set(_sdl3_search_dir "$<TARGET_FILE_DIR:SDL3::SDL3-shared>")
    endif()
    install(CODE "
        set(APP_BUNDLE \"\${CMAKE_INSTALL_PREFIX}/semantic_rhi_cube.app\")
        set(EXE_NAME semantic_rhi_cube)
        set(SEARCH_DIRS \"${_sdl3_search_dir}\")
        include(\"${CMAKE_CURRENT_SOURCE_DIR}/cmake/BundleMacOSDylibs.cmake\")
    ")
elseif(WIN32)
    install(TARGETS semantic_rhi_cube RUNTIME DESTINATION .)
    install(FILES $<TARGET_RUNTIME_DLLS:semantic_rhi_cube> DESTINATION .)
    if(ENABLE_DX12)
        install(FILES "${APP_PLATFORM_DIR}/windows/Launch-DX12.cmd" DESTINATION .)
    endif()
    if(ENABLE_VULKAN)
        install(FILES ${VK_SPV_FILES} DESTINATION shaders)
        install(FILES "${APP_PLATFORM_DIR}/windows/Launch-Vulkan.cmd" DESTINATION .)
    endif()
else()
    install(TARGETS semantic_rhi_cube RUNTIME DESTINATION .)
    if(TARGET SDL3::SDL3-shared)
        install(CODE "
            file(MAKE_DIRECTORY \"\${CMAKE_INSTALL_PREFIX}/lib\")
            file(COPY_FILE \"$<TARGET_FILE:SDL3::SDL3-shared>\"
                 \"\${CMAKE_INSTALL_PREFIX}/lib/$<TARGET_SONAME_FILE_NAME:SDL3::SDL3-shared>\")
        ")
    endif()
    if(ENABLE_VULKAN)
        install(FILES ${VK_SPV_FILES} DESTINATION shaders)
    endif()
    install(FILES "${APP_PLATFORM_DIR}/linux/io.github.pargame.SemanticRhiCube.desktop"
            PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE GROUP_READ GROUP_EXECUTE WORLD_READ WORLD_EXECUTE
            DESTINATION .)
    install(PROGRAMS "${APP_PLATFORM_DIR}/linux/install-desktop-entry.sh" DESTINATION .)
    install(FILES "${APP_ASSETS_DIR}/icon-256.png" DESTINATION . RENAME semantic-rhi-cube.png)
endif()
