#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <imgui.h>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>

#include "LabApp.hpp"
#include "rhi/Rhi.hpp"

namespace rhi {
#ifdef RHI_ENABLE_METAL
std::unique_ptr<IDevice> createMetalDevice(SDL_Window* window, const DeviceOptions& options);
#endif
#ifdef RHI_ENABLE_VULKAN
std::unique_ptr<IDevice> createVulkanDevice(SDL_Window* window, const DeviceOptions& options);
#endif
#ifdef RHI_ENABLE_DX12
std::unique_ptr<IDevice> createDx12Device(SDL_Window* window, const DeviceOptions& options);
#endif

std::unique_ptr<IDevice> createRhiDevice(BackendKind kind, SDL_Window* window, const DeviceOptions& options) {
    switch (kind) {
#ifdef RHI_ENABLE_METAL
        case BackendKind::Metal:      return createMetalDevice(window, options);
#endif
#ifdef RHI_ENABLE_VULKAN
        case BackendKind::Vulkan:     return createVulkanDevice(window, options);
#endif
#ifdef RHI_ENABLE_DX12
        case BackendKind::Direct3D12: return createDx12Device(window, options);
#endif
        default:
            throw std::runtime_error("Requested RHI backend is not enabled in this build.");
    }
}
} // namespace rhi

int main(int argc, char** argv) {
    rhi::BackendKind backend =
#ifdef RHI_ENABLE_METAL
        rhi::BackendKind::Metal;
#elif defined(RHI_ENABLE_DX12)
        rhi::BackendKind::Direct3D12;
#else
        rhi::BackendKind::Vulkan;
#endif

    bool smokeTest = false;
    rhi::DeviceOptions deviceOptions{};
#ifndef NDEBUG
    deviceOptions.validation = true;
#endif
    for (int i = 1; i < argc; ++i) {
        std::string arg(argv[i]);
        if (arg == "--metal")  backend = rhi::BackendKind::Metal;
        if (arg == "--vulkan") backend = rhi::BackendKind::Vulkan;
        if (arg == "--dx12")   backend = rhi::BackendKind::Direct3D12;
        if (arg == "--smoke")  smokeTest = true;
        if (arg == "--validate") deviceOptions.validation = true;
    }

    SDL_SetAppMetadata("Semantic RHI Cube", "0.1.0", "io.github.pargame.SemanticRhiCube");

    if (!SDL_Init(SDL_INIT_VIDEO)) {
        std::cerr << "SDL_Init failed: " << SDL_GetError() << "\n";
        return 1;
    }

    SDL_WindowFlags flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
    if (backend == rhi::BackendKind::Metal)  flags |= SDL_WINDOW_METAL;
    if (backend == rhi::BackendKind::Vulkan) flags |= SDL_WINDOW_VULKAN;

    SDL_Window* window = SDL_CreateWindow("Semantic RHI Cube — 0-9 Stage Interactive Lab", 1280, 800, flags);
    if (!window) {
        std::cerr << "SDL_CreateWindow failed: " << SDL_GetError() << "\n";
        SDL_Quit();
        return 1;
    }

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    // Double-click launches start with an arbitrary (often read-only) CWD, so keep imgui.ini in the user pref dir.
    static std::string iniPath;
    if (char* prefDir = SDL_GetPrefPath("pargame", "SemanticRhiCube")) {
        iniPath = std::string(prefDir) + "imgui.ini";
        SDL_free(prefDir);
        ImGui::GetIO().IniFilename = iniPath.c_str();
    }
    ImGui::StyleColorsDark();
    ImGui::GetStyle().WindowRounding = 8.0f;
    ImGui::GetStyle().FrameRounding = 5.0f;

    try {
        auto device = rhi::createRhiDevice(backend, window, deviceOptions);
        LabApp app(std::move(device));

        bool running = true;
        bool minimized = (SDL_GetWindowFlags(window) & SDL_WINDOW_MINIMIZED) != 0;
        int frames = 0;
        auto dispatch = [&](const SDL_Event& ev) {
            if (ev.type == SDL_EVENT_WINDOW_MINIMIZED) minimized = true;
            if (ev.type == SDL_EVENT_WINDOW_RESTORED || ev.type == SDL_EVENT_WINDOW_MAXIMIZED) minimized = false;
            if (!app.handleEvent(ev)) running = false;
        };
        while (running) {
            SDL_Event ev;
            // A minimized window has no drawable surface; block on events instead of spinning.
            if (minimized && SDL_WaitEvent(&ev)) dispatch(ev);
            while (SDL_PollEvent(&ev)) dispatch(ev);
            if (!running || minimized) continue;
            app.tickAndRender();
            if (smokeTest && ++frames >= 5) {
                running = false;
            }
        }
    } catch (const std::exception& e) {
        std::cerr << "Fatal error: " << e.what() << "\n";
        // GUI-subsystem / bundle launches have no visible console, so surface the error.
        if (!smokeTest) {
            SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Semantic RHI Cube", e.what(), window);
        }
        ImGui::DestroyContext();
        SDL_DestroyWindow(window);
        SDL_Quit();
        return 1;
    }

    ImGui::DestroyContext();
    SDL_DestroyWindow(window);
    SDL_Quit();
    return 0;
}
