cmake_minimum_required(VERSION 3.22)

project(SemanticRhiCube LANGUAGES CXX)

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
target_include_directories(imgui_lib PUBLIC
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

add_executable(semantic_rhi_cube ${APP_SOURCES})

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

    add_custom_command(TARGET semantic_rhi_cube POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:semantic_rhi_cube>/shaders"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${VK_SPV_FILES} "$<TARGET_FILE_DIR:semantic_rhi_cube>/shaders/"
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
