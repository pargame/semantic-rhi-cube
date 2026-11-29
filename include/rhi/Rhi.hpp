#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>
#include "RhiTypes.hpp"

struct SDL_Window;

namespace rhi {

class IBuffer {
public:
    virtual ~IBuffer() = default;
    virtual size_t size() const noexcept = 0;
};

class ITexture {
public:
    virtual ~ITexture() = default;
    virtual const TextureDesc& desc() const noexcept = 0;
};

class IPipelineState {
public:
    virtual ~IPipelineState() = default;
    virtual const PipelineDesc& desc() const noexcept = 0;
};

class ICommandList {
public:
    virtual ~ICommandList() = default;
    virtual void begin() = 0;
    virtual void end() = 0;
    virtual void barrier(ITexture* texture, ResourceState before, ResourceState after, const char* label = "") = 0;
    virtual void beginRenderPass(const RenderPassDesc& desc) = 0;
    virtual void endRenderPass() = 0;
    virtual void setViewport(float x, float y, float w, float h) = 0;
    virtual void setScissor(uint32_t x, uint32_t y, uint32_t w, uint32_t h) = 0;
    virtual void setPipeline(IPipelineState* pipeline) = 0;
    virtual void setVertexBuffer(IBuffer* buffer) = 0;
    virtual void setIndexBuffer(IBuffer* buffer) = 0;
    virtual void setUniform(const void* data, size_t size) = 0;
    virtual void setTexture(ITexture* texture, SamplerKind sampler) = 0;
    virtual void drawIndexed(uint32_t indexCount) = 0;
    virtual void drawFullscreenTriangle() = 0;
    virtual void renderImGui() = 0;
    virtual void* native() noexcept = 0;
};

class ISwapchain {
public:
    virtual ~ISwapchain() = default;
    virtual uint32_t width() const noexcept = 0;
    virtual uint32_t height() const noexcept = 0;
    virtual TextureFormat format() const noexcept = 0;
    virtual bool vsync() const noexcept = 0;
    virtual void setVSync(bool enabled) = 0;
    virtual void resize(uint32_t width, uint32_t height) = 0;
};

class IDevice {
public:
    virtual ~IDevice() = default;
    virtual AdapterInfo adapterInfo() const = 0;
    virtual ISwapchain* swapchain() noexcept = 0;
    virtual std::unique_ptr<IBuffer> createBuffer(BufferUsage usage, const void* initialData, size_t size) = 0;
    virtual std::unique_ptr<ITexture> createTexture(const TextureDesc& desc) = 0;
    virtual std::unique_ptr<IPipelineState> createPipeline(const PipelineDesc& desc) = 0;
    virtual void setMaxInFlight(int count) = 0;
    virtual int  maxInFlight() const noexcept = 0;
    virtual void waitIdle() = 0;

    // Frame lifecycle
    // Scope that wraps one whole frame (CPU tick + beginFrame..endFrameAndPresent). Backends may
    // override it for per-frame resource scopes (Metal: @autoreleasepool) and to recover a frame
    // aborted by an exception.
    virtual void runFrame(const std::function<void()>& frame) { frame(); }
    virtual ICommandList* beginFrame() = 0;
    virtual void endFrameAndPresent() = 0;
    virtual void beginImGuiFrame() = 0;

    // Telemetry hooks
    virtual double lastGpuFrameMs() const noexcept = 0;
    virtual std::vector<std::string> consumeBarrierLog() = 0;
    virtual std::vector<std::string> consumeValidationLog() = 0;
};

class PipelineCache {
public:
    explicit PipelineCache(IDevice* device) : _device(device) {}

    IPipelineState* getOrCreate(const PipelineDesc& desc, uint64_t& hits, uint64_t& misses, double& lastCompileMs) {
        auto it = _cache.find(desc);
        if (it != _cache.end()) {
            ++hits;
            return it->second.get();
        }
        auto t0 = std::chrono::steady_clock::now();
        auto pso = _device->createPipeline(desc);
        auto t1 = std::chrono::steady_clock::now();
        lastCompileMs = std::chrono::duration<double, std::milli>(t1 - t0).count();
        ++misses;
        IPipelineState* raw = pso.get();
        _cache.emplace(desc, std::move(pso));
        return raw;
    }

    size_t size() const noexcept { return _cache.size(); }

private:
    IDevice* _device;
    std::unordered_map<PipelineDesc, std::unique_ptr<IPipelineState>, PipelineDescHash> _cache;
};

std::unique_ptr<IDevice> createRhiDevice(BackendKind kind, SDL_Window* window, const DeviceOptions& options);

} // namespace rhi
