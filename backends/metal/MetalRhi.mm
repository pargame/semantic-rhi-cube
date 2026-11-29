#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>
#include <SDL3/SDL.h>
#include <SDL3/SDL_metal.h>
#include <imgui.h>
#include <imgui_impl_metal.h>
#include <imgui_impl_sdl3.h>

#include <atomic>
#include <cstring>
#include <memory>
#include <mutex>
#include <semaphore>
#include <stdexcept>
#include <string>
#include <vector>

#include "core/SceneGeometry.hpp"
#include "rhi/Rhi.hpp"
#include "lab_shaders.metal"

namespace rhi {

namespace {

MTLPixelFormat toMetalFormat(TextureFormat f) {
    switch (f) {
        case TextureFormat::BGRA8_UNORM: return MTLPixelFormatBGRA8Unorm;
        case TextureFormat::RGBA16F:     return MTLPixelFormatRGBA16Float;
        case TextureFormat::RGBA8_UNORM: return MTLPixelFormatRGBA8Unorm;
        case TextureFormat::Depth32F:    return MTLPixelFormatDepth32Float;
    }
    return MTLPixelFormatBGRA8Unorm;
}

MTLCullMode toMetalCull(CullMode c) {
    switch (c) {
        case CullMode::None:  return MTLCullModeNone;
        case CullMode::Back:  return MTLCullModeBack;
        case CullMode::Front: return MTLCullModeFront;
    }
    return MTLCullModeBack;
}

class MetalBuffer final : public IBuffer {
public:
    MetalBuffer(id<MTLBuffer> buf, size_t sz) : _buffer(buf), _size(sz) {}
    size_t size() const noexcept override { return _size; }
    id<MTLBuffer> handle() const noexcept { return _buffer; }
private:
    id<MTLBuffer> _buffer;
    size_t _size;
};

class MetalTexture final : public ITexture {
public:
    MetalTexture(id<MTLTexture> tex, const TextureDesc& d) : _texture(tex), _desc(d) {}
    const TextureDesc& desc() const noexcept override { return _desc; }
    id<MTLTexture> handle() const noexcept { return _texture; }
private:
    id<MTLTexture> _texture;
    TextureDesc _desc;
};

class MetalPipeline final : public IPipelineState {
public:
    MetalPipeline(id<MTLRenderPipelineState> pso, id<MTLDepthStencilState> dss, const PipelineDesc& d)
        : _pso(pso), _dss(dss), _desc(d) {}
    const PipelineDesc& desc() const noexcept override { return _desc; }
    id<MTLRenderPipelineState> pso() const noexcept { return _pso; }
    id<MTLDepthStencilState> dss() const noexcept { return _dss; }
private:
    id<MTLRenderPipelineState> _pso;
    id<MTLDepthStencilState> _dss;
    PipelineDesc _desc;
};

class MetalSwapchain final : public ISwapchain {
public:
    MetalSwapchain(CAMetalLayer* layer, uint32_t w, uint32_t h)
        : _layer(layer), _width(w), _height(h) {
        _layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
        _layer.framebufferOnly = YES;
        _layer.displaySyncEnabled = YES;
        _layer.drawableSize = CGSizeMake(w, h);
    }

    uint32_t width() const noexcept override { return _width; }
    uint32_t height() const noexcept override { return _height; }
    TextureFormat format() const noexcept override { return TextureFormat::BGRA8_UNORM; }
    bool vsync() const noexcept override { return _vsync; }

    void setVSync(bool enabled) override {
        _vsync = enabled;
        _layer.displaySyncEnabled = enabled ? YES : NO;
    }

    void resize(uint32_t w, uint32_t h) override {
        if (w == 0 || h == 0) return;
        _width = w;
        _height = h;
        _layer.drawableSize = CGSizeMake(w, h);
    }

    CAMetalLayer* layer() const noexcept { return _layer; }

private:
    CAMetalLayer* _layer;
    uint32_t _width;
    uint32_t _height;
    bool _vsync = true;
};

struct MetalNativeHandles {
    id<MTLCommandBuffer> commandBuffer = nil;
    id<MTLRenderCommandEncoder> encoder = nil;
    MTLRenderPassDescriptor* renderPassDesc = nil;
};

class MetalCommandList final : public ICommandList {
public:
    MetalCommandList(id<MTLSamplerState> linearSamp, id<MTLSamplerState> nearestSamp,
                     std::vector<std::string>& barrierLog)
        : _linearSampler(linearSamp), _nearestSampler(nearestSamp), _barrierLog(barrierLog) {}

    void reset(id<MTLCommandBuffer> cmdBuf, id<CAMetalDrawable> drawable) {
        _cmdBuf = cmdBuf;
        _drawable = drawable;
        _encoder = nil;
        _currentPassDesc = nil;
        _boundIndexBuffer = nil;
    }

    // Drops a frame that was begun but never submitted (e.g. an exception mid-recording).
    void abandon() {
        if (_encoder) [_encoder endEncoding];
        reset(nil, nil);
    }

    void begin() override {}
    void end() override {}

    void barrier(ITexture* texture, ResourceState before, ResourceState after, const char* label) override {
        // Metal 3 driver performs automatic hazard tracking; record transition for educational telemetry
        std::string msg = "[Metal 3 Auto] ";
        if (label && label[0]) { msg += label; msg += ": "; }
        else if (texture && texture->desc().debugName[0]) { msg += texture->desc().debugName; msg += ": "; }
        msg += toString(before);
        msg += " -> ";
        msg += toString(after);
        _barrierLog.push_back(std::move(msg));
    }

    void beginRenderPass(const RenderPassDesc& desc) override {
        MTLRenderPassDescriptor* rpd = [MTLRenderPassDescriptor renderPassDescriptor];
        id<MTLTexture> colorTex = desc.colorTarget
            ? static_cast<MetalTexture*>(desc.colorTarget)->handle()
            : _drawable.texture;

        rpd.colorAttachments[0].texture = colorTex;
        rpd.colorAttachments[0].loadAction = desc.clearColor ? MTLLoadActionClear : MTLLoadActionLoad;
        rpd.colorAttachments[0].clearColor = MTLClearColorMake(
            desc.clearValue.r, desc.clearValue.g, desc.clearValue.b, desc.clearValue.a);

        if (desc.resolveTarget) {
            rpd.colorAttachments[0].resolveTexture = static_cast<MetalTexture*>(desc.resolveTarget)->handle();
            rpd.colorAttachments[0].storeAction = MTLStoreActionMultisampleResolve;
        } else {
            rpd.colorAttachments[0].storeAction = MTLStoreActionStore;
        }

        if (desc.depthTarget) {
            rpd.depthAttachment.texture = static_cast<MetalTexture*>(desc.depthTarget)->handle();
            rpd.depthAttachment.loadAction = desc.clearDepth ? MTLLoadActionClear : MTLLoadActionLoad;
            rpd.depthAttachment.clearDepth = desc.clearDepthValue;
            rpd.depthAttachment.storeAction = MTLStoreActionDontCare;
        }

        _currentPassDesc = rpd;
        _encoder = [_cmdBuf renderCommandEncoderWithDescriptor:rpd];
    }

    void endRenderPass() override {
        if (_encoder) {
            [_encoder endEncoding];
            _encoder = nil;
        }
    }

    void setViewport(float x, float y, float w, float h) override {
        MTLViewport vp{x, y, w, h, 0.0, 1.0};
        [_encoder setViewport:vp];
    }

    void setScissor(uint32_t x, uint32_t y, uint32_t w, uint32_t h) override {
        MTLScissorRect sc{x, y, w, h};
        [_encoder setScissorRect:sc];
    }

    void setPipeline(IPipelineState* pipeline) override {
        auto* mp = static_cast<MetalPipeline*>(pipeline);
        [_encoder setRenderPipelineState:mp->pso()];
        if (mp->dss()) {
            [_encoder setDepthStencilState:mp->dss()];
        }
        [_encoder setFrontFacingWinding:MTLWindingCounterClockwise];
        [_encoder setCullMode:toMetalCull(mp->desc().cullMode)];
        [_encoder setTriangleFillMode:(mp->desc().fillMode == FillMode::Wireframe)
                                          ? MTLTriangleFillModeLines
                                          : MTLTriangleFillModeFill];
    }

    void setVertexBuffer(IBuffer* buffer) override {
        auto* mb = static_cast<MetalBuffer*>(buffer);
        [_encoder setVertexBuffer:mb->handle() offset:0 atIndex:0];
    }

    void setIndexBuffer(IBuffer* buffer) override {
        _boundIndexBuffer = static_cast<MetalBuffer*>(buffer)->handle();
    }

    void setUniform(const void* data, size_t size) override {
        [_encoder setVertexBytes:data length:size atIndex:1];
        [_encoder setFragmentBytes:data length:size atIndex:1];
    }

    void setTexture(ITexture* texture, SamplerKind sampler) override {
        auto* mt = static_cast<MetalTexture*>(texture);
        [_encoder setFragmentTexture:mt->handle() atIndex:0];
        [_encoder setFragmentSamplerState:(sampler == SamplerKind::NearestClamp) ? _nearestSampler : _linearSampler
                                  atIndex:0];
    }

    void drawIndexed(uint32_t indexCount) override {
        [_encoder drawIndexedPrimitives:MTLPrimitiveTypeTriangle
                             indexCount:indexCount
                              indexType:MTLIndexTypeUInt16
                            indexBuffer:_boundIndexBuffer
                      indexBufferOffset:0];
    }

    void drawFullscreenTriangle() override {
        [_encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    }

    void renderImGui() override {
        ImDrawData* drawData = ImGui::GetDrawData();
        if (drawData) {
            ImGui_ImplMetal_RenderDrawData(drawData, _cmdBuf, _encoder);
        }
    }

    void* native() noexcept override {
        _handles.commandBuffer = _cmdBuf;
        _handles.encoder = _encoder;
        _handles.renderPassDesc = _currentPassDesc;
        return &_handles;
    }

private:
    id<MTLSamplerState> _linearSampler;
    id<MTLSamplerState> _nearestSampler;
    std::vector<std::string>& _barrierLog;
    id<MTLCommandBuffer> _cmdBuf = nil;
    id<CAMetalDrawable> _drawable = nil;
    id<MTLRenderCommandEncoder> _encoder = nil;
    MTLRenderPassDescriptor* _currentPassDesc = nil;
    id<MTLBuffer> _boundIndexBuffer = nil;
    MetalNativeHandles _handles{};
};

class MetalDevice final : public IDevice {
public:
    explicit MetalDevice(SDL_Window* window) : _window(window) {
        _device = MTLCreateSystemDefaultDevice();
        if (!_device) throw std::runtime_error("Failed to create Metal device");

        _queue = [_device newCommandQueue];
        _metalView = SDL_Metal_CreateView(_window);
        CAMetalLayer* layer = (__bridge CAMetalLayer*)SDL_Metal_GetLayer(_metalView);
        layer.device = _device;

        int w = 0, h = 0;
        SDL_GetWindowSizeInPixels(_window, &w, &h);
        _swapchain = std::make_unique<MetalSwapchain>(layer, static_cast<uint32_t>(w), static_cast<uint32_t>(h));

        NSError* error = nil;
        NSString* src = [NSString stringWithUTF8String:kMetalLabShaderSource];
        _library = [_device newLibraryWithSource:src options:nil error:&error];
        if (!_library) {
            throw std::runtime_error(std::string("MSL compile error: ") +
                                     (error ? error.localizedDescription.UTF8String : "unknown"));
        }

        MTLSamplerDescriptor* linDesc = [[MTLSamplerDescriptor alloc] init];
        linDesc.minFilter = MTLSamplerMinMagFilterLinear;
        linDesc.magFilter = MTLSamplerMinMagFilterLinear;
        linDesc.sAddressMode = MTLSamplerAddressModeClampToEdge;
        linDesc.tAddressMode = MTLSamplerAddressModeClampToEdge;
        _linearSampler = [_device newSamplerStateWithDescriptor:linDesc];

        MTLSamplerDescriptor* nearDesc = [[MTLSamplerDescriptor alloc] init];
        nearDesc.minFilter = MTLSamplerMinMagFilterNearest;
        nearDesc.magFilter = MTLSamplerMinMagFilterNearest;
        nearDesc.sAddressMode = MTLSamplerAddressModeClampToEdge;
        nearDesc.tAddressMode = MTLSamplerAddressModeClampToEdge;
        _nearestSampler = [_device newSamplerStateWithDescriptor:nearDesc];

        _cmdList = std::make_unique<MetalCommandList>(_linearSampler, _nearestSampler, _barrierLog);

        ImGui_ImplSDL3_InitForMetal(_window);
        ImGui_ImplMetal_Init(_device);
    }

    ~MetalDevice() override {
        waitIdle();
        drainImGuiMetalCompletions();
        ImGui_ImplMetal_Shutdown();
        ImGui_ImplSDL3_Shutdown();
        if (_metalView) {
            SDL_Metal_DestroyView(_metalView);
        }
    }

    AdapterInfo adapterInfo() const override {
        AdapterInfo info;
        info.backendName = "Metal 3 (macOS Native)";
        info.deviceName = _device.name ? _device.name.UTF8String : "Apple GPU";
        info.memoryTopology = _device.hasUnifiedMemory ? "Unified Memory (Zero-Copy Shared)" : "Discrete VRAM";
        info.barrierModel = "Driver Auto Hazard Tracking (Metal 3)";
        info.supportsValidationPanel = false;
        info.maxTextureSize = 16384;
        return info;
    }

    ISwapchain* swapchain() noexcept override { return _swapchain.get(); }

    std::unique_ptr<IBuffer> createBuffer(BufferUsage, const void* initialData, size_t size) override {
        id<MTLBuffer> buf = initialData
            ? [_device newBufferWithBytes:initialData length:size options:MTLResourceStorageModeShared]
            : [_device newBufferWithLength:size options:MTLResourceStorageModeShared];
        return std::make_unique<MetalBuffer>(buf, size);
    }

    std::unique_ptr<ITexture> createTexture(const TextureDesc& desc) override {
        MTLTextureDescriptor* td = [[MTLTextureDescriptor alloc] init];
        td.textureType = (desc.sampleCount > 1) ? MTLTextureType2DMultisample : MTLTextureType2D;
        td.pixelFormat = toMetalFormat(desc.format);
        td.width = desc.width;
        td.height = desc.height;
        td.sampleCount = desc.sampleCount;
        td.storageMode = desc.memoryless ? MTLStorageModeMemoryless : MTLStorageModePrivate;
        MTLTextureUsage usage = 0;
        if (desc.renderTarget) usage |= MTLTextureUsageRenderTarget;
        if (desc.shaderRead && !desc.memoryless) usage |= MTLTextureUsageShaderRead;
        td.usage = usage;

        id<MTLTexture> tex = [_device newTextureWithDescriptor:td];
        return std::make_unique<MetalTexture>(tex, desc);
    }

    std::unique_ptr<IPipelineState> createPipeline(const PipelineDesc& desc) override {
        MTLRenderPipelineDescriptor* psoDesc = [[MTLRenderPipelineDescriptor alloc] init];
        psoDesc.rasterSampleCount = desc.sampleCount;
        psoDesc.colorAttachments[0].pixelFormat = toMetalFormat(desc.colorFormat);

        if (desc.passKind == ShaderPassKind::Scene) {
            psoDesc.vertexFunction = [_library newFunctionWithName:@"sceneVertexMain"];
            psoDesc.fragmentFunction = [_library newFunctionWithName:@"sceneFragmentMain"];

            MTLVertexDescriptor* vd = [MTLVertexDescriptor vertexDescriptor];
            vd.attributes[0].format = MTLVertexFormatFloat3;
            vd.attributes[0].offset = offsetof(Vertex, position);
            vd.attributes[0].bufferIndex = 0;
            vd.attributes[1].format = MTLVertexFormatFloat3;
            vd.attributes[1].offset = offsetof(Vertex, normal);
            vd.attributes[1].bufferIndex = 0;
            vd.attributes[2].format = MTLVertexFormatFloat3;
            vd.attributes[2].offset = offsetof(Vertex, color);
            vd.attributes[2].bufferIndex = 0;
            vd.layouts[0].stride = sizeof(Vertex);
            psoDesc.vertexDescriptor = vd;

            if (desc.hasDepth) {
                psoDesc.depthAttachmentPixelFormat = toMetalFormat(desc.depthFormat);
            }
            if (desc.blendEnable) {
                auto* ca = psoDesc.colorAttachments[0];
                ca.blendingEnabled = YES;
                ca.rgbBlendOperation = MTLBlendOperationAdd;
                ca.alphaBlendOperation = MTLBlendOperationAdd;
                ca.sourceRGBBlendFactor = MTLBlendFactorSourceAlpha;
                ca.destinationRGBBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
                ca.sourceAlphaBlendFactor = MTLBlendFactorOne;
                ca.destinationAlphaBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
            }
        } else {
            psoDesc.vertexFunction = [_library newFunctionWithName:@"postVertexMain"];
            psoDesc.fragmentFunction = [_library newFunctionWithName:@"postFragmentMain"];
        }

        NSError* err = nil;
        id<MTLRenderPipelineState> pso = [_device newRenderPipelineStateWithDescriptor:psoDesc error:&err];
        if (!pso) {
            throw std::runtime_error(std::string("Metal PSO creation failed: ") +
                                     (err ? err.localizedDescription.UTF8String : "unknown"));
        }

        id<MTLDepthStencilState> dss = nil;
        if (desc.hasDepth) {
            MTLDepthStencilDescriptor* dsd = [[MTLDepthStencilDescriptor alloc] init];
            dsd.depthCompareFunction = desc.depthTest ? MTLCompareFunctionLess : MTLCompareFunctionAlways;
            dsd.depthWriteEnabled = (desc.depthTest && desc.depthWrite) ? YES : NO;
            dss = [_device newDepthStencilStateWithDescriptor:dsd];
        }

        return std::make_unique<MetalPipeline>(pso, dss, desc);
    }

    void setMaxInFlight(int count) override {
        if (count < 1) count = 1;
        if (count > 3) count = 3;
        if (count == _maxInFlight) return;
        waitIdle();
        _maxInFlight = count;
        // In-flight completion handlers hold their own reference, so the old semaphore outlives
        // any release() still executing on the Metal completion thread.
        _inFlightSem = std::make_shared<InFlightSemaphore>(_maxInFlight);
    }

    int maxInFlight() const noexcept override { return _maxInFlight; }

    // ImGui_ImplMetal_RenderDrawData's completion handler dispatch_async()s a block onto the main
    // queue that dereferences its backend data; running it after ImGui_ImplMetal_Shutdown() is a
    // use-after-free. A sentinel command buffer completes after every earlier one on this queue, and
    // the main queue is FIFO, so once the sentinel's block has run all ImGui blocks have run too.
    void drainImGuiMetalCompletions() {
        if (!_queue) return;
        auto drained = std::make_shared<std::atomic<bool>>(false);
        id<MTLCommandBuffer> sentinel = [_queue commandBuffer];
        [sentinel addCompletedHandler:^(id<MTLCommandBuffer>) {
            dispatch_async(dispatch_get_main_queue(), ^{ drained->store(true); });
        }];
        [sentinel commit];
        [sentinel waitUntilCompleted];
        const double deadline = SDL_GetTicks() + 2000.0;
        while (!drained->load() && SDL_GetTicks() < deadline) {
            CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.01, true);
        }
    }

    // Per-frame autorelease pool (nextDrawable, render pass descriptors, encoders, ImGui temporaries)
    // and frame guard: if recording throws, the acquired in-flight slot is returned so a later
    // waitIdle() cannot block forever.
    void runFrame(const std::function<void()>& frame) override {
        @autoreleasepool {
            try {
                frame();
            } catch (...) {
                abandonFrame();
                throw;
            }
        }
    }

    void waitIdle() override {
        abandonFrame();
        for (int i = 0; i < _maxInFlight; ++i) {
            _inFlightSem->acquire();
        }
        for (int i = 0; i < _maxInFlight; ++i) {
            _inFlightSem->release();
        }
    }

    ICommandList* beginFrame() override {
        abandonFrame();
        _inFlightSem->acquire();
        _barrierLog.clear();
        _currentDrawable = [_swapchain->layer() nextDrawable];
        if (!_currentDrawable) {
            _inFlightSem->release();
            return nullptr;
        }
        _slotHeld = true;
        _currentCmdBuf = [_queue commandBuffer];
        _cmdList->reset(_currentCmdBuf, _currentDrawable);
        return _cmdList.get();
    }

    void endFrameAndPresent() override {
        if (!_currentCmdBuf || !_currentDrawable) return;
        std::shared_ptr<InFlightSemaphore> sem = _inFlightSem;
        auto* gpuMsAtomic = &_lastGpuFrameMsBits;
        [_currentCmdBuf addCompletedHandler:^(id<MTLCommandBuffer> cb) {
            double ms = (cb.GPUEndTime - cb.GPUStartTime) * 1000.0;
            if (ms > 0.0 && ms < 1000.0) {
                uint64_t bits = 0;
                std::memcpy(&bits, &ms, sizeof(double));
                gpuMsAtomic->store(bits, std::memory_order_relaxed);
            }
            sem->release();
        }];
        [_currentCmdBuf presentDrawable:_currentDrawable];
        [_currentCmdBuf commit];
        _slotHeld = false; // ownership of the slot passed to the completion handler
        _currentCmdBuf = nil;
        _currentDrawable = nil;
    }

    void beginImGuiFrame() override {
        MTLRenderPassDescriptor* rpd = [MTLRenderPassDescriptor renderPassDescriptor];
        rpd.colorAttachments[0].texture = _currentDrawable.texture;
        ImGui_ImplMetal_NewFrame(rpd);
        ImGui_ImplSDL3_NewFrame();
        ImGui::NewFrame();
    }

    double lastGpuFrameMs() const noexcept override {
        uint64_t bits = _lastGpuFrameMsBits.load(std::memory_order_relaxed);
        double ms = 0.0;
        std::memcpy(&ms, &bits, sizeof(double));
        return ms;
    }

    std::vector<std::string> consumeBarrierLog() override {
        return _barrierLog;
    }

    std::vector<std::string> consumeValidationLog() override {
        return {};
    }

private:
    using InFlightSemaphore = std::counting_semaphore<3>;

    void abandonFrame() {
        if (!_slotHeld) return;
        _cmdList->abandon();
        _currentCmdBuf = nil;
        _currentDrawable = nil;
        _slotHeld = false;
        _inFlightSem->release();
    }

    SDL_Window* _window = nullptr;
    SDL_MetalView _metalView = nullptr;
    id<MTLDevice> _device = nil;
    id<MTLCommandQueue> _queue = nil;
    id<MTLLibrary> _library = nil;
    id<MTLSamplerState> _linearSampler = nil;
    id<MTLSamplerState> _nearestSampler = nil;
    std::unique_ptr<MetalSwapchain> _swapchain;
    std::unique_ptr<MetalCommandList> _cmdList;
    int _maxInFlight = 3;
    std::shared_ptr<InFlightSemaphore> _inFlightSem = std::make_shared<InFlightSemaphore>(3);
    bool _slotHeld = false;
    id<CAMetalDrawable> _currentDrawable = nil;
    id<MTLCommandBuffer> _currentCmdBuf = nil;
    std::atomic<uint64_t> _lastGpuFrameMsBits{0};
    std::vector<std::string> _barrierLog;
};

} // namespace

// Metal API validation is toggled by the MTL_DEBUG_LAYER environment variable, not in code.
std::unique_ptr<IDevice> createMetalDevice(SDL_Window* window, const DeviceOptions&) {
    return std::make_unique<MetalDevice>(window);
}

} // namespace rhi
