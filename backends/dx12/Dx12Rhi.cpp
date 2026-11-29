#include <SDL3/SDL.h>
#include <d3d12.h>
#include <d3d12sdklayers.h>
#include <d3dcompiler.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <imgui.h>
#include <imgui_impl_dx12.h>
#include <imgui_impl_sdl3.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

#include "core/SceneGeometry.hpp"
#include "rhi/Rhi.hpp"
#include "lab_shaders.hlsl"

using Microsoft::WRL::ComPtr;

namespace rhi {

namespace {

constexpr uint32_t kMaxFramesInFlight = 3;
constexpr uint32_t kSwapBufferCount   = 3;
constexpr size_t   kUniformRingSize   = 65536;

void dxCheck(HRESULT hr, const char* msg) {
    if (FAILED(hr)) {
        throw std::runtime_error(std::string("DX12 error: ") + msg);
    }
}

DXGI_FORMAT toDxgiFormat(TextureFormat f) {
    switch (f) {
        case TextureFormat::BGRA8_UNORM: return DXGI_FORMAT_B8G8R8A8_UNORM;
        case TextureFormat::RGBA16F:     return DXGI_FORMAT_R16G16B16A16_FLOAT;
        case TextureFormat::RGBA8_UNORM: return DXGI_FORMAT_R8G8B8A8_UNORM;
        case TextureFormat::Depth32F:    return DXGI_FORMAT_D32_FLOAT;
    }
    return DXGI_FORMAT_B8G8R8A8_UNORM;
}

D3D12_RESOURCE_STATES toDx12State(ResourceState s) {
    switch (s) {
        case ResourceState::RenderTarget: return D3D12_RESOURCE_STATE_RENDER_TARGET;
        case ResourceState::DepthWrite:   return D3D12_RESOURCE_STATE_DEPTH_WRITE;
        case ResourceState::ShaderRead:   return D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        case ResourceState::Present:      return D3D12_RESOURCE_STATE_PRESENT;
        case ResourceState::CopyDst:      return D3D12_RESOURCE_STATE_COPY_DEST;
    }
    return D3D12_RESOURCE_STATE_COMMON;
}

D3D12_CULL_MODE toDx12Cull(CullMode c) {
    switch (c) {
        case CullMode::None:  return D3D12_CULL_MODE_NONE;
        case CullMode::Back:  return D3D12_CULL_MODE_BACK;
        case CullMode::Front: return D3D12_CULL_MODE_FRONT;
    }
    return D3D12_CULL_MODE_BACK;
}

class Dx12Buffer final : public IBuffer {
public:
    Dx12Buffer(ComPtr<ID3D12Resource> res, size_t sz, void* mapped)
        : _res(std::move(res)), _size(sz), _mapped(mapped) {}
    size_t size() const noexcept override { return _size; }
    ID3D12Resource* handle() const noexcept { return _res.Get(); }
    D3D12_GPU_VIRTUAL_ADDRESS gpuAddress() const noexcept { return _res->GetGPUVirtualAddress(); }
    void* mapped() const noexcept { return _mapped; }
private:
    ComPtr<ID3D12Resource> _res;
    size_t _size;
    void* _mapped;
};

class Dx12Texture final : public ITexture {
public:
    Dx12Texture(ComPtr<ID3D12Resource> res, const TextureDesc& d,
                D3D12_CPU_DESCRIPTOR_HANDLE rtvOrDsv, D3D12_CPU_DESCRIPTOR_HANDLE srvCpu,
                D3D12_GPU_DESCRIPTOR_HANDLE srvGpu, D3D12_RESOURCE_STATES initState)
        : _res(std::move(res)), _desc(d), _rtvOrDsv(rtvOrDsv), _srvCpu(srvCpu), _srvGpu(srvGpu),
          currentState(initState) {}
    const TextureDesc& desc() const noexcept override { return _desc; }
    ID3D12Resource* handle() const noexcept { return _res.Get(); }
    D3D12_CPU_DESCRIPTOR_HANDLE rtvOrDsv() const noexcept { return _rtvOrDsv; }
    D3D12_GPU_DESCRIPTOR_HANDLE srvGpu() const noexcept { return _srvGpu; }
    D3D12_RESOURCE_STATES currentState;
private:
    ComPtr<ID3D12Resource> _res;
    TextureDesc _desc;
    D3D12_CPU_DESCRIPTOR_HANDLE _rtvOrDsv{};
    D3D12_CPU_DESCRIPTOR_HANDLE _srvCpu{};
    D3D12_GPU_DESCRIPTOR_HANDLE _srvGpu{};
};

class Dx12Pipeline final : public IPipelineState {
public:
    Dx12Pipeline(ComPtr<ID3D12PipelineState> pso, const PipelineDesc& d)
        : _pso(std::move(pso)), _desc(d) {}
    const PipelineDesc& desc() const noexcept override { return _desc; }
    ID3D12PipelineState* handle() const noexcept { return _pso.Get(); }
private:
    ComPtr<ID3D12PipelineState> _pso;
    PipelineDesc _desc;
};

class Dx12Swapchain final : public ISwapchain {
public:
    Dx12Swapchain(ID3D12Device* dev, ID3D12CommandQueue* queue, IDXGIFactory4* factory,
                  HWND hwnd, ID3D12DescriptorHeap* rtvHeap, uint32_t rtvStep, uint32_t w, uint32_t h)
        : _device(dev), _rtvHeap(rtvHeap), _rtvStep(rtvStep), _width(w), _height(h) {
        ComPtr<IDXGIFactory5> factory5;
        if (SUCCEEDED(factory->QueryInterface(IID_PPV_ARGS(&factory5)))) {
            BOOL allowTearing = FALSE;
            if (SUCCEEDED(factory5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &allowTearing, sizeof(allowTearing)))) {
                _allowTearing = (allowTearing == TRUE);
            }
        }

        DXGI_SWAP_CHAIN_DESC1 scd{};
        scd.Width = w;
        scd.Height = h;
        scd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        scd.BufferCount = kSwapBufferCount;
        scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        scd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        scd.SampleDesc.Count = 1;
        scd.Flags = _allowTearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;

        ComPtr<IDXGISwapChain1> sc1;
        dxCheck(factory->CreateSwapChainForHwnd(queue, hwnd, &scd, nullptr, nullptr, &sc1), "CreateSwapChainForHwnd");
        dxCheck(sc1.As(&_swapchain), "QueryInterface IDXGISwapChain3");
        acquireBackbuffers();
    }

    uint32_t width() const noexcept override { return _width; }
    uint32_t height() const noexcept override { return _height; }
    TextureFormat format() const noexcept override { return TextureFormat::BGRA8_UNORM; }
    bool vsync() const noexcept override { return _vsync; }
    void setVSync(bool enabled) override { _vsync = enabled; }

    void resize(uint32_t w, uint32_t h) override {
        if (w == 0 || h == 0) return;
        for (auto& b : _backbuffers) b.Reset();
        dxCheck(_swapchain->ResizeBuffers(kSwapBufferCount, w, h, DXGI_FORMAT_B8G8R8A8_UNORM,
                                          _allowTearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0), "ResizeBuffers");
        _width = w;
        _height = h;
        acquireBackbuffers();
    }

    uint32_t currentBackbufferIndex() const noexcept { return _swapchain->GetCurrentBackBufferIndex(); }
    ID3D12Resource* currentBackbuffer() const noexcept { return _backbuffers[currentBackbufferIndex()].Get(); }
    D3D12_RESOURCE_STATES& currentState() noexcept { return _states[currentBackbufferIndex()]; }
    D3D12_CPU_DESCRIPTOR_HANDLE currentRtv() const noexcept {
        auto h = _rtvHeap->GetCPUDescriptorHandleForHeapStart();
        h.ptr += static_cast<SIZE_T>(currentBackbufferIndex()) * _rtvStep;
        return h;
    }

    void present() {
        UINT interval = _vsync ? 1 : 0;
        UINT flags = (!_vsync && _allowTearing) ? DXGI_PRESENT_ALLOW_TEARING : 0;
        dxCheck(_swapchain->Present(interval, flags), "IDXGISwapChain3::Present");
    }

private:
    void acquireBackbuffers() {
        auto start = _rtvHeap->GetCPUDescriptorHandleForHeapStart();
        for (uint32_t i = 0; i < kSwapBufferCount; ++i) {
            dxCheck(_swapchain->GetBuffer(i, IID_PPV_ARGS(&_backbuffers[i])), "GetBuffer");
            D3D12_CPU_DESCRIPTOR_HANDLE h{start.ptr + static_cast<SIZE_T>(i) * _rtvStep};
            _device->CreateRenderTargetView(_backbuffers[i].Get(), nullptr, h);
            _states[i] = D3D12_RESOURCE_STATE_PRESENT;
        }
    }

    ID3D12Device* _device;
    ID3D12DescriptorHeap* _rtvHeap;
    uint32_t _rtvStep;
    ComPtr<IDXGISwapChain3> _swapchain;
    std::array<ComPtr<ID3D12Resource>, kSwapBufferCount> _backbuffers;
    std::array<D3D12_RESOURCE_STATES, kSwapBufferCount> _states{};
    uint32_t _width;
    uint32_t _height;
    bool _vsync = true;
    bool _allowTearing = false;
};

class Dx12CommandList final : public ICommandList {
public:
    Dx12CommandList(ID3D12GraphicsCommandList* cmd, Dx12Swapchain* sc, ID3D12RootSignature* rootSig,
                    ID3D12DescriptorHeap* srvHeap, ID3D12DescriptorHeap* samplerHeap, uint32_t samplerStep,
                    Dx12Buffer** uniformRings, ID3D12QueryHeap* timestampHeap, ID3D12Resource* timestampReadback,
                    std::vector<std::string>& barrierLog, std::vector<std::string>& validationLog)
        : _cmd(cmd), _swapchain(sc), _rootSig(rootSig), _srvHeap(srvHeap),
          _samplerHeap(samplerHeap), _samplerStep(samplerStep),
          _uniformRings(uniformRings), _timestampHeap(timestampHeap), _timestampReadback(timestampReadback),
          _barrierLog(barrierLog), _validationLog(validationLog) {}

    void resetSlot(uint32_t slot) {
        _frameSlot = slot;
        _uniformOffset = 0;
        _activeMsaaSrc = nullptr;
        _activeResolveDst = nullptr;
    }

    void begin() override {
        if (_timestampHeap) {
            _cmd->EndQuery(_timestampHeap, D3D12_QUERY_TYPE_TIMESTAMP, _frameSlot * 2);
        }
        _cmd->SetGraphicsRootSignature(_rootSig);
        ID3D12DescriptorHeap* heaps[] = {_srvHeap, _samplerHeap};
        _cmd->SetDescriptorHeaps(2, heaps);
        _cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    }

    void end() override {
        if (_timestampHeap && _timestampReadback) {
            _cmd->EndQuery(_timestampHeap, D3D12_QUERY_TYPE_TIMESTAMP, _frameSlot * 2 + 1);
            _cmd->ResolveQueryData(_timestampHeap, D3D12_QUERY_TYPE_TIMESTAMP, _frameSlot * 2, 2,
                                   _timestampReadback, static_cast<UINT64>(_frameSlot) * 2 * sizeof(uint64_t));
        }
        dxCheck(_cmd->Close(), "ID3D12GraphicsCommandList::Close");
    }

    void barrier(ITexture* texture, ResourceState before, ResourceState after, const char* label) override {
        ID3D12Resource* res = nullptr;
        D3D12_RESOURCE_STATES* curState = nullptr;
        if (texture) {
            auto* dt = static_cast<Dx12Texture*>(texture);
            res = dt->handle();
            curState = &dt->currentState;
        } else {
            res = _swapchain->currentBackbuffer();
            curState = &_swapchain->currentState();
        }
        if (*curState != toDx12State(before)) {
            _validationLog.push_back(std::string("[Barrier Mismatch] ") + (label ? label : "") +
                                     " declared before=" + toString(before));
        }
        D3D12_RESOURCE_STATES target = toDx12State(after);
        if (*curState == target) return;

        D3D12_RESOURCE_BARRIER b{};
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition.pResource = res;
        b.Transition.StateBefore = *curState;
        b.Transition.StateAfter = target;
        b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        _cmd->ResourceBarrier(1, &b);
        *curState = target;

        std::string msg = "[DX12 Barrier] ";
        if (label && label[0]) { msg += label; msg += ": "; }
        msg += toString(before);
        msg += " -> ";
        msg += toString(after);
        _barrierLog.push_back(std::move(msg));
    }

    void beginRenderPass(const RenderPassDesc& desc) override {
        D3D12_CPU_DESCRIPTOR_HANDLE rtv = desc.colorTarget
            ? static_cast<Dx12Texture*>(desc.colorTarget)->rtvOrDsv()
            : _swapchain->currentRtv();
        D3D12_CPU_DESCRIPTOR_HANDLE dsv{};
        D3D12_CPU_DESCRIPTOR_HANDLE* pDsv = nullptr;
        if (desc.depthTarget) {
            dsv = static_cast<Dx12Texture*>(desc.depthTarget)->rtvOrDsv();
            pDsv = &dsv;
        }

        _cmd->OMSetRenderTargets(1, &rtv, FALSE, pDsv);
        if (desc.clearColor) {
            float c[4] = {desc.clearValue.r, desc.clearValue.g, desc.clearValue.b, desc.clearValue.a};
            _cmd->ClearRenderTargetView(rtv, c, 0, nullptr);
        }
        if (desc.depthTarget && desc.clearDepth) {
            _cmd->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_DEPTH, desc.clearDepthValue, 0, 0, nullptr);
        }

        _activeMsaaSrc = desc.resolveTarget ? static_cast<Dx12Texture*>(desc.colorTarget) : nullptr;
        _activeResolveDst = desc.resolveTarget ? static_cast<Dx12Texture*>(desc.resolveTarget) : nullptr;
    }

    void endRenderPass() override {
        if (_activeMsaaSrc && _activeResolveDst) {
            auto transitionRaw = [&](Dx12Texture* t, D3D12_RESOURCE_STATES dst) {
                if (t->currentState == dst) return;
                D3D12_RESOURCE_BARRIER b{};
                b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                b.Transition.pResource = t->handle();
                b.Transition.StateBefore = t->currentState;
                b.Transition.StateAfter = dst;
                b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                _cmd->ResourceBarrier(1, &b);
                t->currentState = dst;
            };
            transitionRaw(_activeMsaaSrc, D3D12_RESOURCE_STATE_RESOLVE_SOURCE);
            transitionRaw(_activeResolveDst, D3D12_RESOURCE_STATE_RESOLVE_DEST);
            _cmd->ResolveSubresource(_activeResolveDst->handle(), 0, _activeMsaaSrc->handle(), 0,
                                     toDxgiFormat(_activeResolveDst->desc().format));
            transitionRaw(_activeMsaaSrc, D3D12_RESOURCE_STATE_RENDER_TARGET);
            transitionRaw(_activeResolveDst, D3D12_RESOURCE_STATE_RENDER_TARGET);
            _activeMsaaSrc = nullptr;
            _activeResolveDst = nullptr;
        }
    }

    void setViewport(float x, float y, float w, float h) override {
        D3D12_VIEWPORT vp{x, y, w, h, 0.0f, 1.0f};
        _cmd->RSSetViewports(1, &vp);
    }

    void setScissor(uint32_t x, uint32_t y, uint32_t w, uint32_t h) override {
        D3D12_RECT r{static_cast<LONG>(x), static_cast<LONG>(y), static_cast<LONG>(x + w), static_cast<LONG>(y + h)};
        _cmd->RSSetScissorRects(1, &r);
    }

    void setPipeline(IPipelineState* pipeline) override {
        auto* dp = static_cast<Dx12Pipeline*>(pipeline);
        _boundPassKind = dp->desc().passKind;
        _cmd->SetPipelineState(dp->handle());
    }

    void setVertexBuffer(IBuffer* buffer) override {
        auto* db = static_cast<Dx12Buffer*>(buffer);
        D3D12_VERTEX_BUFFER_VIEW vbv{db->gpuAddress(), static_cast<UINT>(db->size()), sizeof(Vertex)};
        _cmd->IASetVertexBuffers(0, 1, &vbv);
    }

    void setIndexBuffer(IBuffer* buffer) override {
        auto* db = static_cast<Dx12Buffer*>(buffer);
        D3D12_INDEX_BUFFER_VIEW ibv{db->gpuAddress(), static_cast<UINT>(db->size()), DXGI_FORMAT_R16_UINT};
        _cmd->IASetIndexBuffer(&ibv);
    }

    void setUniform(const void* data, size_t size) override {
        size_t aligned = (size + 255) & ~size_t(255);
        // Wrapping would overwrite uniforms of earlier draws the GPU has not consumed yet.
        if (_uniformOffset + aligned > kUniformRingSize) {
            throw std::runtime_error("DX12 uniform ring exhausted for this frame (64 KiB); raise kUniformRingSize");
        }
        std::memcpy(static_cast<char*>(_uniformRings[_frameSlot]->mapped()) + _uniformOffset, data, size);
        D3D12_GPU_VIRTUAL_ADDRESS addr = _uniformRings[_frameSlot]->gpuAddress() + _uniformOffset;
        _uniformOffset += aligned;
        UINT rootIdx = (_boundPassKind == ShaderPassKind::Scene) ? 0 : 1;
        _cmd->SetGraphicsRootConstantBufferView(rootIdx, addr);
    }

    void setTexture(ITexture* texture, SamplerKind sampler) override {
        auto* dt = static_cast<Dx12Texture*>(texture);
        _cmd->SetGraphicsRootDescriptorTable(2, dt->srvGpu());
        D3D12_GPU_DESCRIPTOR_HANDLE sampH = _samplerHeap->GetGPUDescriptorHandleForHeapStart();
        if (sampler == SamplerKind::NearestClamp) {
            sampH.ptr += _samplerStep;
        }
        _cmd->SetGraphicsRootDescriptorTable(3, sampH);
    }

    void drawIndexed(uint32_t indexCount) override {
        _cmd->DrawIndexedInstanced(indexCount, 1, 0, 0, 0);
    }

    void drawFullscreenTriangle() override {
        _cmd->DrawInstanced(3, 1, 0, 0);
    }

    void renderImGui() override {
        ImDrawData* drawData = ImGui::GetDrawData();
        if (drawData) {
            ImGui_ImplDX12_RenderDrawData(drawData, _cmd);
        }
    }

    void* native() noexcept override { return _cmd; }

private:
    ID3D12GraphicsCommandList* _cmd;
    Dx12Swapchain* _swapchain;
    ID3D12RootSignature* _rootSig;
    ID3D12DescriptorHeap* _srvHeap;
    ID3D12DescriptorHeap* _samplerHeap;
    uint32_t _samplerStep;
    Dx12Buffer** _uniformRings;
    ID3D12QueryHeap* _timestampHeap = nullptr;
    ID3D12Resource* _timestampReadback = nullptr;
    std::vector<std::string>& _barrierLog;
    std::vector<std::string>& _validationLog;
    uint32_t _frameSlot = 0;
    size_t _uniformOffset = 0;
    ShaderPassKind _boundPassKind = ShaderPassKind::Scene;
    Dx12Texture* _activeMsaaSrc = nullptr;
    Dx12Texture* _activeResolveDst = nullptr;
};

struct SrvHeapAllocator {
    ID3D12DescriptorHeap* heap = nullptr;
    uint32_t step = 0;
    uint32_t nextIdx = 16; // 0..15 reserved for RHI scene textures; 16..63 for ImGui
};

class Dx12Device final : public IDevice {
public:
    Dx12Device(SDL_Window* window, const DeviceOptions& options) : _window(window) {
        // Must be enabled before device creation; fails without the Graphics Tools optional feature.
        if (options.validation) {
            ComPtr<ID3D12Debug> debug;
            if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)))) {
                debug->EnableDebugLayer();
                _validationActive = true;
            } else {
                SDL_Log("D3D12 debug layer requested but unavailable (install Graphics Tools); continuing without it.");
            }
        }

        ComPtr<IDXGIFactory4> factory;
        dxCheck(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "CreateDXGIFactory1");

        ComPtr<IDXGIAdapter1> adapter;
        for (UINT i = 0; factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i) {
            DXGI_ADAPTER_DESC1 desc{};
            adapter->GetDesc1(&desc);
            if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) continue;
            if (SUCCEEDED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&_device)))) {
                char buf[256]{};
                WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, buf, sizeof(buf), nullptr, nullptr);
                _adapterName = buf;
                break;
            }
        }
        if (!_device) throw std::runtime_error("Failed to create D3D12 device");
        if (_validationActive && FAILED(_device.As(&_infoQueue))) _infoQueue.Reset();

        D3D12_COMMAND_QUEUE_DESC qd{};
        qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        dxCheck(_device->CreateCommandQueue(&qd, IID_PPV_ARGS(&_queue)), "CreateCommandQueue");

        // Descriptor heaps
        D3D12_DESCRIPTOR_HEAP_DESC rtvHd{D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 32, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
        dxCheck(_device->CreateDescriptorHeap(&rtvHd, IID_PPV_ARGS(&_rtvHeap)), "CreateDescriptorHeap(RTV)");
        _rtvStep = _device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);

        D3D12_DESCRIPTOR_HEAP_DESC dsvHd{D3D12_DESCRIPTOR_HEAP_TYPE_DSV, 8, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
        dxCheck(_device->CreateDescriptorHeap(&dsvHd, IID_PPV_ARGS(&_dsvHeap)), "CreateDescriptorHeap(DSV)");
        _dsvStep = _device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_DSV);

        D3D12_DESCRIPTOR_HEAP_DESC srvHd{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 64, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
        dxCheck(_device->CreateDescriptorHeap(&srvHd, IID_PPV_ARGS(&_srvHeap)), "CreateDescriptorHeap(SRV)");
        _srvStep = _device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

        D3D12_DESCRIPTOR_HEAP_DESC sampHd{D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER, 2, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
        dxCheck(_device->CreateDescriptorHeap(&sampHd, IID_PPV_ARGS(&_samplerHeap)), "CreateDescriptorHeap(Sampler)");
        _samplerStep = _device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER);
        {
            D3D12_SAMPLER_DESC sd{};
            sd.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
            sd.AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
            sd.AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
            sd.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
            sd.MaxLOD = D3D12_FLOAT32_MAX;
            auto sh = _samplerHeap->GetCPUDescriptorHandleForHeapStart();
            _device->CreateSampler(&sd, sh);
            sd.Filter = D3D12_FILTER_MIN_MAG_MIP_POINT;
            sh.ptr += _samplerStep;
            _device->CreateSampler(&sd, sh);
        }

        HWND hwnd = static_cast<HWND>(SDL_GetPointerProperty(SDL_GetWindowProperties(_window), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr));
        int w = 0, h = 0;
        SDL_GetWindowSizeInPixels(_window, &w, &h);
        _swapchain = std::make_unique<Dx12Swapchain>(_device.Get(), _queue.Get(), factory.Get(), hwnd,
                                                     _rtvHeap.Get(), _rtvStep, static_cast<uint32_t>(w), static_cast<uint32_t>(h));
        _nextRtvIdx = kSwapBufferCount;

        // Root signature: [0]=b0 SceneCBV, [1]=b1 PostCBV, [2]=t0 SRV table, [3]=s0 Sampler table
        D3D12_DESCRIPTOR_RANGE srvRange{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0, 0};
        D3D12_DESCRIPTOR_RANGE sampRange{D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER, 1, 0, 0, 0};
        std::array<D3D12_ROOT_PARAMETER, 4> params{};
        params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        params[0].Descriptor = {0, 0};
        params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        params[1].Descriptor = {1, 0};
        params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[2].DescriptorTable = {1, &srvRange};
        params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[3].DescriptorTable = {1, &sampRange};
        params[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

        D3D12_ROOT_SIGNATURE_DESC rsd{};
        rsd.NumParameters = static_cast<UINT>(params.size());
        rsd.pParameters = params.data();
        rsd.NumStaticSamplers = 0;
        rsd.pStaticSamplers = nullptr;
        rsd.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;

        ComPtr<ID3DBlob> sigBlob, errBlob;
        dxCheck(D3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &sigBlob, &errBlob), "SerializeRootSignature");
        dxCheck(_device->CreateRootSignature(0, sigBlob->GetBufferPointer(), sigBlob->GetBufferSize(), IID_PPV_ARGS(&_rootSig)), "CreateRootSignature");

        // Compile HLSL shaders
        _sceneVS = compileShader("sceneVertexMain", "vs_5_0");
        _scenePS = compileShader("sceneFragmentMain", "ps_5_0");
        _postVS  = compileShader("postVertexMain", "vs_5_0");
        _postPS  = compileShader("postFragmentMain", "ps_5_0");

        // Command allocators, list, fences, uniform rings
        dxCheck(_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&_fence)), "CreateFence");
        _fenceEvent = CreateEvent(nullptr, FALSE, FALSE, nullptr);
        for (uint32_t i = 0; i < kMaxFramesInFlight; ++i) {
            dxCheck(_device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&_allocs[i])), "CreateCommandAllocator");
            auto ub = createUploadBuffer(kUniformRingSize);
            _uniformRingPtrs[i] = ub.get();
            _uniformRings[i] = std::move(ub);
        }
        dxCheck(_device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, _allocs[0].Get(), nullptr, IID_PPV_ARGS(&_cmdListRaw)), "CreateCommandList");
        _cmdListRaw->Close();

        if (SUCCEEDED(_queue->GetTimestampFrequency(&_timestampFreq)) && _timestampFreq > 0) {
            D3D12_QUERY_HEAP_DESC qhd{};
            qhd.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
            qhd.Count = kMaxFramesInFlight * 2;
            if (SUCCEEDED(_device->CreateQueryHeap(&qhd, IID_PPV_ARGS(&_timestampHeap)))) {
                D3D12_HEAP_PROPERTIES rhp{D3D12_HEAP_TYPE_READBACK};
                D3D12_RESOURCE_DESC rrd{};
                rrd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
                rrd.Width = kMaxFramesInFlight * 2 * sizeof(uint64_t);
                rrd.Height = 1;
                rrd.DepthOrArraySize = 1;
                rrd.MipLevels = 1;
                rrd.SampleDesc.Count = 1;
                rrd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
                if (SUCCEEDED(_device->CreateCommittedResource(
                        &rhp, D3D12_HEAP_FLAG_NONE, &rrd, D3D12_RESOURCE_STATE_COPY_DEST,
                        nullptr, IID_PPV_ARGS(&_timestampReadback)))) {
                    void* mapped = nullptr;
                    if (SUCCEEDED(_timestampReadback->Map(0, nullptr, &mapped))) {
                        _timestampMapped = static_cast<const uint64_t*>(mapped);
                    } else {
                        _timestampReadback.Reset();
                        _timestampHeap.Reset();
                    }
                } else {
                    _timestampHeap.Reset();
                }
            }
        }

        _cmdList = std::make_unique<Dx12CommandList>(_cmdListRaw.Get(), _swapchain.get(), _rootSig.Get(),
                                                     _srvHeap.Get(), _samplerHeap.Get(), _samplerStep,
                                                     _uniformRingPtrs.data(), _timestampHeap.Get(), _timestampReadback.Get(),
                                                     _barrierLog, _validationLog);

        // ImGui DX12 init
        _srvAlloc.heap = _srvHeap.Get();
        _srvAlloc.step = _srvStep;
        ImGui_ImplSDL3_InitForD3D(_window);
        ImGui_ImplDX12_InitInfo initInfo{};
        initInfo.Device = _device.Get();
        initInfo.CommandQueue = _queue.Get();
        initInfo.NumFramesInFlight = kMaxFramesInFlight;
        initInfo.RTVFormat = DXGI_FORMAT_B8G8R8A8_UNORM;
        initInfo.SrvDescriptorHeap = _srvHeap.Get();
        initInfo.UserData = &_srvAlloc;
        initInfo.SrvDescriptorAllocFn = [](ImGui_ImplDX12_InitInfo* info, D3D12_CPU_DESCRIPTOR_HANDLE* outCpu, D3D12_GPU_DESCRIPTOR_HANDLE* outGpu) {
            auto* a = static_cast<SrvHeapAllocator*>(info->UserData);
            uint32_t idx = a->nextIdx++;
            outCpu->ptr = a->heap->GetCPUDescriptorHandleForHeapStart().ptr + static_cast<SIZE_T>(idx) * a->step;
            outGpu->ptr = a->heap->GetGPUDescriptorHandleForHeapStart().ptr + static_cast<UINT64>(idx) * a->step;
        };
        initInfo.SrvDescriptorFreeFn = [](ImGui_ImplDX12_InitInfo*, D3D12_CPU_DESCRIPTOR_HANDLE, D3D12_GPU_DESCRIPTOR_HANDLE) {};
        ImGui_ImplDX12_Init(&initInfo);
    }

    ~Dx12Device() override {
        waitIdle();
        if (_timestampReadback && _timestampMapped) {
            _timestampReadback->Unmap(0, nullptr);
            _timestampMapped = nullptr;
        }
        ImGui_ImplDX12_Shutdown();
        ImGui_ImplSDL3_Shutdown();
        if (_fenceEvent) CloseHandle(_fenceEvent);
    }

    AdapterInfo adapterInfo() const override {
        AdapterInfo info;
        info.backendName = "Direct3D 12 (Windows Native)";
        info.deviceName = _adapterName;
        info.memoryTopology = "Upload Heap Buffers + Default Heap Textures";
        info.barrierModel = "Explicit D3D12_RESOURCE_BARRIER";
        info.supportsValidationPanel = true;
        info.validationLayerActive = _infoQueue != nullptr;
        info.maxTextureSize = 16384;
        return info;
    }

    ISwapchain* swapchain() noexcept override { return _swapchain.get(); }

    std::unique_ptr<IBuffer> createBuffer(BufferUsage, const void* initialData, size_t size) override {
        auto b = createUploadBuffer(size);
        if (initialData) std::memcpy(b->mapped(), initialData, size);
        return b;
    }

    std::unique_ptr<ITexture> createTexture(const TextureDesc& desc) override {
        D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
        D3D12_RESOURCE_DESC rd{};
        rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        rd.Width = desc.width;
        rd.Height = desc.height;
        rd.DepthOrArraySize = 1;
        rd.MipLevels = 1;
        rd.Format = toDxgiFormat(desc.format);
        rd.SampleDesc.Count = desc.sampleCount;
        rd.Flags = (desc.format == TextureFormat::Depth32F)
            ? D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL
            : D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;

        // Start each texture in the state it rests in between frames, so the first barrier after a
        // (re)creation matches the declared `before` state: sampled single-sample color targets rest
        // in ShaderRead (written in Pass 1, read in Pass 2), MSAA color in RenderTarget, depth in DepthWrite.
        D3D12_RESOURCE_STATES initState = D3D12_RESOURCE_STATE_RENDER_TARGET;
        if (desc.format == TextureFormat::Depth32F) {
            initState = D3D12_RESOURCE_STATE_DEPTH_WRITE;
        } else if (desc.shaderRead && desc.sampleCount == 1) {
            initState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        }
        D3D12_CLEAR_VALUE cv{};
        cv.Format = rd.Format;
        if (desc.format == TextureFormat::Depth32F) cv.DepthStencil.Depth = 1.0f;
        else { cv.Color[0] = 0.03f; cv.Color[1] = 0.045f; cv.Color[2] = 0.08f; cv.Color[3] = 1.0f; }

        ComPtr<ID3D12Resource> res;
        dxCheck(_device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, initState, &cv, IID_PPV_ARGS(&res)), "CreateTexture");

        D3D12_CPU_DESCRIPTOR_HANDLE rtvOrDsv{};
        D3D12_CPU_DESCRIPTOR_HANDLE srvCpu{};
        D3D12_GPU_DESCRIPTOR_HANDLE srvGpu{};

        if (desc.format == TextureFormat::Depth32F) {
            uint32_t idx = (_nextDsvIdx++) % 8;
            rtvOrDsv.ptr = _dsvHeap->GetCPUDescriptorHandleForHeapStart().ptr + static_cast<SIZE_T>(idx) * _dsvStep;
            _device->CreateDepthStencilView(res.Get(), nullptr, rtvOrDsv);
        } else {
            uint32_t ridx = kSwapBufferCount + ((_nextRtvIdx++) % (32 - kSwapBufferCount));
            rtvOrDsv.ptr = _rtvHeap->GetCPUDescriptorHandleForHeapStart().ptr + static_cast<SIZE_T>(ridx) * _rtvStep;
            _device->CreateRenderTargetView(res.Get(), nullptr, rtvOrDsv);
            if (desc.shaderRead && desc.sampleCount == 1) {
                uint32_t sidx = (_nextRhiSrvIdx++) % 16;
                srvCpu.ptr = _srvHeap->GetCPUDescriptorHandleForHeapStart().ptr + static_cast<SIZE_T>(sidx) * _srvStep;
                srvGpu.ptr = _srvHeap->GetGPUDescriptorHandleForHeapStart().ptr + static_cast<UINT64>(sidx) * _srvStep;
                _device->CreateShaderResourceView(res.Get(), nullptr, srvCpu);
            }
        }

        return std::make_unique<Dx12Texture>(std::move(res), desc, rtvOrDsv, srvCpu, srvGpu, initState);
    }

    std::unique_ptr<IPipelineState> createPipeline(const PipelineDesc& desc) override {
        D3D12_GRAPHICS_PIPELINE_STATE_DESC pso{};
        pso.pRootSignature = _rootSig.Get();

        std::array<D3D12_INPUT_ELEMENT_DESC, 3> il = {{
            {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(Vertex, position), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
            {"NORMAL",   0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(Vertex, normal),   D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
            {"COLOR",    0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(Vertex, color),    D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0}
        }};

        if (desc.passKind == ShaderPassKind::Scene) {
            pso.VS = {_sceneVS->GetBufferPointer(), _sceneVS->GetBufferSize()};
            pso.PS = {_scenePS->GetBufferPointer(), _scenePS->GetBufferSize()};
            pso.InputLayout = {il.data(), static_cast<UINT>(il.size())};
        } else {
            pso.VS = {_postVS->GetBufferPointer(), _postVS->GetBufferSize()};
            pso.PS = {_postPS->GetBufferPointer(), _postPS->GetBufferSize()};
        }

        pso.RasterizerState.FillMode = (desc.fillMode == FillMode::Wireframe) ? D3D12_FILL_MODE_WIREFRAME : D3D12_FILL_MODE_SOLID;
        pso.RasterizerState.CullMode = toDx12Cull(desc.cullMode);
        pso.RasterizerState.FrontCounterClockwise = TRUE;
        pso.RasterizerState.DepthClipEnable = TRUE;

        auto& rt0 = pso.BlendState.RenderTarget[0];
        rt0.BlendEnable = FALSE;
        rt0.LogicOpEnable = FALSE;
        rt0.SrcBlend = D3D12_BLEND_ONE;
        rt0.DestBlend = D3D12_BLEND_ZERO;
        rt0.BlendOp = D3D12_BLEND_OP_ADD;
        rt0.SrcBlendAlpha = D3D12_BLEND_ONE;
        rt0.DestBlendAlpha = D3D12_BLEND_ZERO;
        rt0.BlendOpAlpha = D3D12_BLEND_OP_ADD;
        rt0.LogicOp = D3D12_LOGIC_OP_NOOP;
        rt0.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        if (desc.blendEnable) {
            rt0.BlendEnable = TRUE;
            rt0.SrcBlend = D3D12_BLEND_SRC_ALPHA;
            rt0.DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
            rt0.BlendOp = D3D12_BLEND_OP_ADD;
            rt0.SrcBlendAlpha = D3D12_BLEND_ONE;
            rt0.DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
            rt0.BlendOpAlpha = D3D12_BLEND_OP_ADD;
        }

        pso.DepthStencilState.DepthEnable = (desc.hasDepth && desc.depthTest) ? TRUE : FALSE;
        pso.DepthStencilState.DepthWriteMask = (desc.hasDepth && desc.depthTest && desc.depthWrite)
            ? D3D12_DEPTH_WRITE_MASK_ALL : D3D12_DEPTH_WRITE_MASK_ZERO;
        pso.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS;
        pso.DepthStencilState.StencilEnable = FALSE;
        pso.DepthStencilState.StencilReadMask = D3D12_DEFAULT_STENCIL_READ_MASK;
        pso.DepthStencilState.StencilWriteMask = D3D12_DEFAULT_STENCIL_WRITE_MASK;
        const D3D12_DEPTH_STENCILOP_DESC defaultStencilOp = {
            D3D12_STENCIL_OP_KEEP, D3D12_STENCIL_OP_KEEP, D3D12_STENCIL_OP_KEEP, D3D12_COMPARISON_FUNC_ALWAYS
        };
        pso.DepthStencilState.FrontFace = defaultStencilOp;
        pso.DepthStencilState.BackFace = defaultStencilOp;

        pso.SampleMask = UINT_MAX;
        pso.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        pso.NumRenderTargets = 1;
        pso.RTVFormats[0] = toDxgiFormat(desc.colorFormat);
        pso.DSVFormat = desc.hasDepth ? toDxgiFormat(desc.depthFormat) : DXGI_FORMAT_UNKNOWN;
        pso.SampleDesc.Count = desc.sampleCount;

        ComPtr<ID3D12PipelineState> out;
        dxCheck(_device->CreateGraphicsPipelineState(&pso, IID_PPV_ARGS(&out)), "CreateGraphicsPipelineState");
        return std::make_unique<Dx12Pipeline>(std::move(out), desc);
    }

    void setMaxInFlight(int count) override {
        count = std::clamp(count, 1, static_cast<int>(kMaxFramesInFlight));
        if (count == _maxInFlight) return;
        waitIdle();
        _maxInFlight = count;
        _frameSlot = 0;
    }

    int maxInFlight() const noexcept override { return _maxInFlight; }

    void waitIdle() override {
        ++_fenceValue;
        _queue->Signal(_fence.Get(), _fenceValue);
        if (_fence->GetCompletedValue() < _fenceValue) {
            _fence->SetEventOnCompletion(_fenceValue, _fenceEvent);
            WaitForSingleObject(_fenceEvent, INFINITE);
        }
    }

    ICommandList* beginFrame() override {
        if (_fence->GetCompletedValue() < _slotFenceValues[_frameSlot]) {
            _fence->SetEventOnCompletion(_slotFenceValues[_frameSlot], _fenceEvent);
            WaitForSingleObject(_fenceEvent, INFINITE);
        }
        if (_timestampMapped && _timestampFreq > 0 && _slotHasTimestamp[_frameSlot]) {
            const uint64_t t0 = _timestampMapped[_frameSlot * 2];
            const uint64_t t1 = _timestampMapped[_frameSlot * 2 + 1];
            if (t1 >= t0) {
                _lastGpuFrameMs = static_cast<double>(t1 - t0) * 1000.0 / static_cast<double>(_timestampFreq);
            }
        }
        dxCheck(_allocs[_frameSlot]->Reset(), "CommandAllocator::Reset");
        dxCheck(_cmdListRaw->Reset(_allocs[_frameSlot].Get(), nullptr), "CommandList::Reset");
        _barrierLog.clear();
        _cmdList->resetSlot(_frameSlot);
        return _cmdList.get();
    }

    void endFrameAndPresent() override {
        ID3D12CommandList* lists[] = {_cmdListRaw.Get()};
        _queue->ExecuteCommandLists(1, lists);
        _swapchain->present();
        ++_fenceValue;
        _queue->Signal(_fence.Get(), _fenceValue);
        _slotFenceValues[_frameSlot] = _fenceValue;
        if (_timestampHeap) _slotHasTimestamp[_frameSlot] = true;
        _frameSlot = (_frameSlot + 1) % static_cast<uint32_t>(_maxInFlight);
    }

    void beginImGuiFrame() override {
        ImGui_ImplDX12_NewFrame();
        ImGui_ImplSDL3_NewFrame();
        ImGui::NewFrame();
    }

    double lastGpuFrameMs() const noexcept override { return _lastGpuFrameMs; }
    std::vector<std::string> consumeBarrierLog() override { return _barrierLog; }
    std::vector<std::string> consumeValidationLog() override {
        auto out = std::move(_validationLog);
        _validationLog.clear();
        if (_infoQueue) {
            const UINT64 count = _infoQueue->GetNumStoredMessages();
            for (UINT64 i = 0; i < count && out.size() < 64; ++i) {
                SIZE_T len = 0;
                if (FAILED(_infoQueue->GetMessage(i, nullptr, &len)) || len == 0) continue;
                std::vector<char> buf(len);
                auto* m = reinterpret_cast<D3D12_MESSAGE*>(buf.data());
                if (FAILED(_infoQueue->GetMessage(i, m, &len))) continue;
                if (m->Severity > D3D12_MESSAGE_SEVERITY_WARNING) continue; // skip INFO / MESSAGE
                const char* tag = (m->Severity == D3D12_MESSAGE_SEVERITY_WARNING) ? "[D3D12 Warning] " : "[D3D12 Error] ";
                out.push_back(std::string(tag) + (m->pDescription ? m->pDescription : ""));
            }
            _infoQueue->ClearStoredMessages();
        }
        return out;
    }

private:
    ComPtr<ID3DBlob> compileShader(const char* entry, const char* target) {
        ComPtr<ID3DBlob> blob, err;
        HRESULT hr = D3DCompile(kDx12LabShaderSource, std::strlen(kDx12LabShaderSource),
                                "lab_shaders.hlsl", nullptr, nullptr, entry, target, 0, 0, &blob, &err);
        if (FAILED(hr)) {
            throw std::runtime_error(std::string("HLSL compile error: ") +
                                     (err ? static_cast<const char*>(err->GetBufferPointer()) : "unknown"));
        }
        return blob;
    }

    std::unique_ptr<Dx12Buffer> createUploadBuffer(size_t size) {
        D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_UPLOAD};
        D3D12_RESOURCE_DESC rd{};
        rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        rd.Width = (size + 255) & ~size_t(255);
        rd.Height = 1;
        rd.DepthOrArraySize = 1;
        rd.MipLevels = 1;
        rd.SampleDesc.Count = 1;
        rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        ComPtr<ID3D12Resource> res;
        dxCheck(_device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&res)), "CreateUploadBuffer");
        void* mapped = nullptr;
        D3D12_RANGE rr{0, 0};
        dxCheck(res->Map(0, &rr, &mapped), "Map(UploadBuffer)");
        return std::make_unique<Dx12Buffer>(std::move(res), size, mapped);
    }

    SDL_Window* _window;
    std::string _adapterName = "Direct3D 12 GPU";
    ComPtr<ID3D12Device> _device;
    bool _validationActive = false;
    ComPtr<ID3D12InfoQueue> _infoQueue;
    ComPtr<ID3D12CommandQueue> _queue;
    ComPtr<ID3D12DescriptorHeap> _rtvHeap;
    ComPtr<ID3D12DescriptorHeap> _dsvHeap;
    ComPtr<ID3D12DescriptorHeap> _srvHeap;
    ComPtr<ID3D12DescriptorHeap> _samplerHeap;
    uint32_t _rtvStep = 0, _dsvStep = 0, _srvStep = 0, _samplerStep = 0;
    uint32_t _nextRtvIdx = 0, _nextDsvIdx = 0, _nextRhiSrvIdx = 0;
    SrvHeapAllocator _srvAlloc{};
    ComPtr<ID3D12RootSignature> _rootSig;
    ComPtr<ID3DBlob> _sceneVS, _scenePS, _postVS, _postPS;
    std::array<ComPtr<ID3D12CommandAllocator>, kMaxFramesInFlight> _allocs;
    ComPtr<ID3D12GraphicsCommandList> _cmdListRaw;
    ComPtr<ID3D12Fence> _fence;
    HANDLE _fenceEvent = nullptr;
    uint64_t _fenceValue = 0;
    std::array<uint64_t, kMaxFramesInFlight> _slotFenceValues{};
    ComPtr<ID3D12QueryHeap> _timestampHeap;
    ComPtr<ID3D12Resource> _timestampReadback;
    const uint64_t* _timestampMapped = nullptr;
    UINT64 _timestampFreq = 0;
    std::array<bool, kMaxFramesInFlight> _slotHasTimestamp{};
    double _lastGpuFrameMs = 0.0;
    std::array<std::unique_ptr<Dx12Buffer>, kMaxFramesInFlight> _uniformRings;
    std::array<Dx12Buffer*, kMaxFramesInFlight> _uniformRingPtrs{};
    std::unique_ptr<Dx12Swapchain> _swapchain;
    std::unique_ptr<Dx12CommandList> _cmdList;
    int _maxInFlight = 3;
    uint32_t _frameSlot = 0;
    std::vector<std::string> _barrierLog;
    std::vector<std::string> _validationLog;
};

} // namespace

std::unique_ptr<IDevice> createDx12Device(SDL_Window* window, const DeviceOptions& options) {
    return std::make_unique<Dx12Device>(window, options);
}

} // namespace rhi
