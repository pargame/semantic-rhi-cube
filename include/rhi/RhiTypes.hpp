#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>

namespace rhi {

enum class BackendKind {
    Metal,
    Vulkan,
    Direct3D12
};

// 5-state minimal texture barrier enum (Section 3.3 of docs/rhi-architecture-plan.md)
enum class ResourceState : uint8_t {
    RenderTarget,
    DepthWrite,
    ShaderRead,
    Present,
    CopyDst
};

inline const char* toString(ResourceState s) noexcept {
    switch (s) {
        case ResourceState::RenderTarget: return "RenderTarget";
        case ResourceState::DepthWrite:   return "DepthWrite";
        case ResourceState::ShaderRead:   return "ShaderRead";
        case ResourceState::Present:      return "Present";
        case ResourceState::CopyDst:      return "CopyDst";
    }
    return "Unknown";
}

enum class TextureFormat : uint8_t {
    BGRA8_UNORM,
    RGBA16F,
    RGBA8_UNORM,
    Depth32F
};

enum class CullMode : uint8_t {
    None = 0,
    Back = 1,
    Front = 2
};

enum class FillMode : uint8_t {
    Solid = 0,
    Wireframe = 1
};

enum class SamplerKind : uint8_t {
    LinearClamp = 0,
    NearestClamp = 1
};

enum class ShaderPassKind : uint8_t {
    Scene = 0,
    PostProcess = 1
};

enum class BufferUsage : uint8_t {
    Vertex,
    Index,
    Uniform
};

struct TextureDesc {
    uint32_t      width = 1;
    uint32_t      height = 1;
    TextureFormat format = TextureFormat::RGBA16F;
    uint32_t      sampleCount = 1;
    bool          renderTarget = true;
    bool          shaderRead = true;
    bool          memoryless = false;
    const char*   debugName = "";
};

struct PipelineDesc {
    ShaderPassKind passKind = ShaderPassKind::Scene;
    TextureFormat  colorFormat = TextureFormat::RGBA16F;
    TextureFormat  depthFormat = TextureFormat::Depth32F;
    bool           hasDepth = true;
    uint32_t       sampleCount = 1;
    CullMode       cullMode = CullMode::Back;
    FillMode       fillMode = FillMode::Solid;
    bool           depthTest = true;
    bool           depthWrite = true;
    bool           blendEnable = false;

    bool operator==(const PipelineDesc& o) const noexcept {
        return passKind == o.passKind &&
               colorFormat == o.colorFormat &&
               depthFormat == o.depthFormat &&
               hasDepth == o.hasDepth &&
               sampleCount == o.sampleCount &&
               cullMode == o.cullMode &&
               fillMode == o.fillMode &&
               depthTest == o.depthTest &&
               depthWrite == o.depthWrite &&
               blendEnable == o.blendEnable;
    }
};

struct PipelineDescHash {
    size_t operator()(const PipelineDesc& d) const noexcept {
        size_t h = 1469598103934665603ULL;
        auto mix = [&](size_t v) { h ^= v; h *= 1099511628211ULL; };
        mix(static_cast<size_t>(d.passKind));
        mix(static_cast<size_t>(d.colorFormat));
        mix(static_cast<size_t>(d.depthFormat));
        mix(static_cast<size_t>(d.hasDepth));
        mix(static_cast<size_t>(d.sampleCount));
        mix(static_cast<size_t>(d.cullMode));
        mix(static_cast<size_t>(d.fillMode));
        mix(static_cast<size_t>(d.depthTest));
        mix(static_cast<size_t>(d.depthWrite));
        mix(static_cast<size_t>(d.blendEnable));
        return h;
    }
};

struct AdapterInfo {
    std::string backendName;
    std::string deviceName;
    std::string memoryTopology;
    std::string barrierModel;
    bool        supportsValidationPanel = false;
    bool        validationLayerActive = false; // driver-side checker (Vulkan validation / D3D12 debug layer) is on
    bool        supportsWireframe = true; // Vulkan: VkPhysicalDeviceFeatures::fillModeNonSolid
    uint32_t    maxTextureSize = 0;
};

struct DeviceOptions {
    // Request the API's validation layer; backends fall back silently when it is not installed.
    bool validation = false;
};

struct ClearColor {
    float r = 0.04f;
    float g = 0.06f;
    float b = 0.10f;
    float a = 1.0f;
};

class ITexture;

struct RenderPassDesc {
    ITexture*  colorTarget = nullptr;     // nullptr = current swapchain backbuffer
    ITexture*  resolveTarget = nullptr;   // optional MSAA resolve target
    ITexture*  depthTarget = nullptr;     // optional depth target
    bool       clearColor = true;
    ClearColor clearValue{};
    bool       clearDepth = true;
    float      clearDepthValue = 1.0f;
    uint32_t   width = 0;
    uint32_t   height = 0;
};

} // namespace rhi
