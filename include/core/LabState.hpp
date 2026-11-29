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

struct LabPreset;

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
    int sampleCount = 4; // one of kMsaaOptions
    int pixelScale = 1;  // 1..8: Scene Pass renders at 1/N resolution, upscaled with nearest sampling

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
    int  quantizeBits = 8; // one of kQuantizeOptions

    // Stage 9: Temporal Isolation & VSync
    int  maxInFlight = 3; // 1..3
    bool vsync = true;

    void applyPreset(const LabPreset& preset);
};

// Allowed values for discrete settings; UI combos are generated from these tables.
struct IntOption {
    int         value;
    const char* label;
};

inline constexpr std::array<IntOption, 2> kMsaaOptions = {{
    {1, "1x (Off)"},
    {4, "4x MSAA"},
}};

inline constexpr std::array<IntOption, 3> kQuantizeOptions = {{
    {8, "8-bit (256)"},
    {4, "4-bit (16)"},
    {2, "2-bit (4)"},
}};

struct LabPreset {
    const char* label;
    void (*apply)(LabSettings&);
    bool resetAll = false;
};

// Applied on top of LabSettings{} defaults. The two glass presets also set a camera angle because
// the sorting/blending artifact they demonstrate is only visible from that view.
inline constexpr std::array<LabPreset, 10> kLabPresets = {{
    {"Default",            [](LabSettings&) {}, true},
    {"4. Culling Off",     [](LabSettings& s) { s.cullMode = 0; s.wireframe = true; }},
    {"5. Aliasing",        [](LabSettings& s) { s.sampleCount = 1; s.pixelScale = 6; }},
    {"6. Z-Test Broken",   [](LabSettings& s) { s.depthTest = false; }},
    {"6. Glass Unsorted",  [](LabSettings& s) {
        s.showGlass = true;
        s.sortGlass = false;
        s.cameraYaw = 0.45f;
        s.cameraPitch = 0.15f;
    }},
    {"6. Gamma Blend",     [](LabSettings& s) {
        s.showGlass = true;
        s.sortGlass = true;
        s.gammaSpaceBlend = true;
        s.cameraYaw = 0.35f;
    }},
    {"7. PBR Metal",       [](LabSettings& s) {
        s.shading = ShadingMode::PBR;
        s.roughness = 0.15f;
        s.metallic = 0.92f;
        s.lightIntensity = 2.8f;
    }},
    {"8. HDR Clamp",       [](LabSettings& s) {
        s.shading = ShadingMode::PBR;
        s.roughness = 0.2f;
        s.metallic = 0.4f;
        s.lightIntensity = 6.5f;
        s.toneMap = ToneMapMode::Clamp;
    }},
    {"8. Gamma Off",       [](LabSettings& s) { s.srgbEncode = false; }},
    {"8. 2-Bit",           [](LabSettings& s) { s.quantizeBits = 2; }},
}};

// Resets visual/render settings only; time, observer and frame pacing (Stages 2, 3, 9) carry over
// unless the preset itself overrides them.
inline void LabSettings::applyPreset(const LabPreset& preset) {
    LabSettings next{};
    if (!preset.resetAll) {
        next.paused = paused;
        next.rotationSpeed = rotationSpeed;
        next.cameraYaw = cameraYaw;
        next.cameraPitch = cameraPitch;
        next.cameraDistance = cameraDistance;
        next.fovDeg = fovDeg;
        next.maxInFlight = maxInFlight;
        next.vsync = vsync;
    }
    preset.apply(next);
    *this = next;
}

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
