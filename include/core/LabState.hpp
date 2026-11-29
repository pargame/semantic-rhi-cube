#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>
#include "Math3D.hpp"

enum class ProjectionMode : int { Perspective = 0, Orthographic = 1 };
enum class ShadingMode : int { Silhouette = 0, Lambert = 1, PBR = 2 };
enum class ToneMapMode : int { Clamp = 0, Reinhard = 1, ACES = 2 };

struct alignas(16) SceneUniforms {
    Matrix4x4 modelMatrix;
    Matrix4x4 viewMatrix;
    Matrix4x4 projectionMatrix;
    std::array<float, 4> lightDirIntensity; // xyz = normalized dir, w = intensity
    std::array<float, 4> cameraPosMode;     // xyz = camera world pos, w = shadingMode (0/1/2)
    std::array<float, 4> materialParams;    // x = roughness, y = metallic, z = alpha, w = gammaEncodeOut (0/1)
    std::array<float, 4> colorOverride;     // rgb = tint (if w > 0.5), w = useOverride
};

static_assert(sizeof(SceneUniforms) % 16 == 0);

struct alignas(16) PostUniforms {
    float exposure = 1.0f;
    int   toneMapMode = 2;       // 0=Clamp, 1=Reinhard, 2=ACES
    int   srgbEncode = 1;        // 1=On, 0=Off
    int   quantizeBits = 8;      // 8, 4, 2
    int   decodeGammaInput = 0;  // 1 when Scene Pass used RGBA8_UNORM gamma blending
    int   pad0 = 0;
    int   pad1 = 0;
    int   pad2 = 0;
};

static_assert(sizeof(PostUniforms) == 32);

struct LabSettings {
    // Stage 2: Time
    bool  paused = false;
    float rotationSpeed = 1.0f;

    // Stage 3: Observer
    float cameraYaw = 0.0f;
    float cameraPitch = 0.25f;
    float cameraDistance = 4.6f;
    float fovDeg = 45.0f;

    // Stage 4: Culling & Projection
    ProjectionMode projection = ProjectionMode::Perspective;
    int  cullMode = 1; // 0=None, 1=Back, 2=Front
    bool wireframe = false;

    // Stage 5: Discretization & MSAA
    int sampleCount = 4; // 1 or 4
    int pixelScale = 1;  // 1, 4, 8

    // Stage 6: Occlusion & Transparency
    bool depthTest = true;
    bool showGlass = false;
    bool sortGlass = true;
    bool gammaSpaceBlend = false;

    // Stage 7: Optical Shading
    ShadingMode shading = ShadingMode::PBR;
    float roughness = 0.35f;
    float metallic = 0.25f;
    float lightAzimuth = 0.6f;
    float lightElevation = 0.7f;

    // Stage 8: Color Space & Quantization
    float lightIntensity = 1.8f;
    float exposure = 1.0f;
    ToneMapMode toneMap = ToneMapMode::ACES;
    bool srgbEncode = true;
    int  quantizeBits = 8; // 8, 4, 2

    // Stage 9: Temporal Isolation & VSync
    int  maxInFlight = 3; // 1..3
    bool vsync = true;

    void applyPreset(const char* name) {
        *this = LabSettings{};
        std::string n(name);
        if (n == "culling-off") {
            cullMode = 0;
            wireframe = true;
        } else if (n == "aliasing") {
            sampleCount = 1;
            pixelScale = 6;
        } else if (n == "ztest-off") {
            depthTest = false;
        } else if (n == "glass-unsorted") {
            showGlass = true;
            sortGlass = false;
            cameraYaw = 0.45f;
            cameraPitch = 0.15f;
        } else if (n == "gamma-blend") {
            showGlass = true;
            sortGlass = true;
            gammaSpaceBlend = true;
            cameraYaw = 0.35f;
        } else if (n == "pbr-metal") {
            shading = ShadingMode::PBR;
            roughness = 0.15f;
            metallic = 0.92f;
            lightIntensity = 2.8f;
        } else if (n == "hdr-clamp") {
            shading = ShadingMode::PBR;
            roughness = 0.2f;
            metallic = 0.4f;
            lightIntensity = 6.5f;
            toneMap = ToneMapMode::Clamp;
        } else if (n == "gamma-off") {
            srgbEncode = false;
        } else if (n == "quantize-2bit") {
            quantizeBits = 2;
        }
    }
};

struct TelemetryState {
    uint64_t psoHits = 0;
    uint64_t psoMisses = 0;
    double   lastPsoCompileMs = 0.0;
    uint32_t renegotiationCount = 0;
    uint32_t currentWidth = 0;
    uint32_t currentHeight = 0;
    double   fps = 0.0;
    double   cpuFrameMs = 0.0;
    double   gpuFrameMs = 0.0;
    std::vector<std::string> barrierLog;
    std::vector<std::string> validationLog;
};
