#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>
#include <vulkan/vulkan.h>
#include <imgui.h>
#include <imgui_impl_sdl3.h>
#include <imgui_impl_vulkan.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

#include "core/SceneGeometry.hpp"
#include "rhi/Rhi.hpp"

namespace rhi {

namespace {

constexpr uint32_t kMaxFramesInFlight = 3;
constexpr size_t   kUniformRingSize   = 65536;
constexpr size_t   kUniformRange      = 512; // dynamic-UBO descriptor range: max bytes per setUniform()
constexpr const char* kValidationLayer = "VK_LAYER_KHRONOS_validation";

void vkCheck(VkResult r, const char* msg) {
    if (r != VK_SUCCESS) {
        throw std::runtime_error(std::string("Vulkan error (") + std::to_string(static_cast<int>(r)) + "): " + msg);
    }
}

VkFormat toVkFormat(TextureFormat f) {
    switch (f) {
        case TextureFormat::BGRA8_UNORM: return VK_FORMAT_B8G8R8A8_UNORM;
        case TextureFormat::RGBA16F:     return VK_FORMAT_R16G16B16A16_SFLOAT;
        case TextureFormat::RGBA8_UNORM: return VK_FORMAT_R8G8B8A8_UNORM;
        case TextureFormat::Depth32F:    return VK_FORMAT_D32_SFLOAT;
    }
    return VK_FORMAT_B8G8R8A8_UNORM;
}

VkCullModeFlags toVkCull(CullMode c) {
    switch (c) {
        case CullMode::None:  return VK_CULL_MODE_NONE;
        case CullMode::Back:  return VK_CULL_MODE_BACK_BIT;
        case CullMode::Front: return VK_CULL_MODE_FRONT_BIT;
    }
    return VK_CULL_MODE_BACK_BIT;
}

VkImageLayout toVkLayout(ResourceState s) {
    switch (s) {
        case ResourceState::RenderTarget: return VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        case ResourceState::DepthWrite:   return VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
        case ResourceState::ShaderRead:   return VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        case ResourceState::Present:      return VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        case ResourceState::CopyDst:      return VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    }
    return VK_IMAGE_LAYOUT_GENERAL;
}

std::vector<char> readSpvFile(const std::string& filename) {
    // SDL_GetBasePath(): exe dir on Windows/Linux, Contents/Resources/ inside a macOS .app.
    // Check it first so double-click launches work regardless of the CWD.
    std::vector<std::filesystem::path> candidates;
    if (const char* base = SDL_GetBasePath()) {
        const std::filesystem::path basePath(base);
        candidates.push_back(basePath / "shaders" / filename);
        candidates.push_back(basePath / ".." / "Resources" / "shaders" / filename);
        candidates.push_back(basePath / ".." / "MacOS" / "shaders" / filename);
    }
    candidates.push_back(std::filesystem::path("shaders") / filename);
    for (const auto& p : candidates) {
        std::ifstream f(p, std::ios::binary | std::ios::ate);
        if (f.is_open()) {
            size_t sz = static_cast<size_t>(f.tellg());
            std::vector<char> buf(sz);
            f.seekg(0);
            f.read(buf.data(), static_cast<std::streamsize>(sz));
            return buf;
        }
    }
    throw std::runtime_error("Failed to open SPIR-V shader: " + filename);
}

uint32_t findMemoryType(VkPhysicalDevice phys, uint32_t typeFilter, VkMemoryPropertyFlags props) {
    VkPhysicalDeviceMemoryProperties mp{};
    vkGetPhysicalDeviceMemoryProperties(phys, &mp);
    for (uint32_t i = 0; i < mp.memoryTypeCount; ++i) {
        if ((typeFilter & (1u << i)) && (mp.memoryTypes[i].propertyFlags & props) == props) {
            return i;
        }
    }
    throw std::runtime_error("Failed to find suitable Vulkan memory type");
}

class VulkanBuffer final : public IBuffer {
public:
    VulkanBuffer(VkDevice dev, VkBuffer buf, VkDeviceMemory mem, size_t sz, void* mapped = nullptr)
        : _device(dev), _buffer(buf), _memory(mem), _size(sz), _mapped(mapped) {}
    ~VulkanBuffer() override {
        if (_mapped) vkUnmapMemory(_device, _memory);
        if (_buffer) vkDestroyBuffer(_device, _buffer, nullptr);
        if (_memory) vkFreeMemory(_device, _memory, nullptr);
    }
    size_t size() const noexcept override { return _size; }
    VkBuffer handle() const noexcept { return _buffer; }
    void* mapped() const noexcept { return _mapped; }
private:
    VkDevice _device;
    VkBuffer _buffer;
    VkDeviceMemory _memory;
    size_t _size;
    void* _mapped;
};

class VulkanTexture final : public ITexture {
public:
    VulkanTexture(VkDevice dev, VkImage img, VkDeviceMemory mem, VkImageView view, const TextureDesc& d)
        : _device(dev), _image(img), _memory(mem), _view(view), _desc(d) {}
    ~VulkanTexture() override {
        if (_view) vkDestroyImageView(_device, _view, nullptr);
        if (_image) vkDestroyImage(_device, _image, nullptr);
        if (_memory) vkFreeMemory(_device, _memory, nullptr);
    }
    const TextureDesc& desc() const noexcept override { return _desc; }
    VkImage image() const noexcept { return _image; }
    VkImageView view() const noexcept { return _view; }
    VkImageLayout currentLayout = VK_IMAGE_LAYOUT_UNDEFINED;
private:
    VkDevice _device;
    VkImage _image;
    VkDeviceMemory _memory;
    VkImageView _view;
    TextureDesc _desc;
};

class VulkanPipeline final : public IPipelineState {
public:
    VulkanPipeline(VkDevice dev, VkPipeline p, const PipelineDesc& d) : _device(dev), _pipeline(p), _desc(d) {}
    ~VulkanPipeline() override {
        if (_pipeline) vkDestroyPipeline(_device, _pipeline, nullptr);
    }
    const PipelineDesc& desc() const noexcept override { return _desc; }
    VkPipeline handle() const noexcept { return _pipeline; }
private:
    VkDevice _device;
    VkPipeline _pipeline;
    PipelineDesc _desc;
};

class VulkanSwapchain final : public ISwapchain {
public:
    VulkanSwapchain(VkPhysicalDevice phys, VkDevice dev, VkSurfaceKHR surf, uint32_t w, uint32_t h)
        : _phys(phys), _device(dev), _surface(surf) {
        create(w, h, true);
    }
    ~VulkanSwapchain() override { destroy(); }

    uint32_t width() const noexcept override { return _extent.width; }
    uint32_t height() const noexcept override { return _extent.height; }
    TextureFormat format() const noexcept override { return TextureFormat::BGRA8_UNORM; }
    bool vsync() const noexcept override { return _vsync; }

    void setVSync(bool enabled) override {
        if (_vsync == enabled) return;
        vkDeviceWaitIdle(_device);
        create(_extent.width, _extent.height, enabled);
    }

    void resize(uint32_t w, uint32_t h) override {
        if (w == 0 || h == 0) return;
        vkDeviceWaitIdle(_device);
        create(w, h, _vsync);
    }

    VkSwapchainKHR handle() const noexcept { return _swapchain; }
    VkFormat vkFormat() const noexcept { return _vkFormat; }
    uint32_t imageCount() const noexcept { return static_cast<uint32_t>(_images.size()); }
    VkImage image(uint32_t idx) const noexcept { return _images[idx]; }
    VkImageView view(uint32_t idx) const noexcept { return _views[idx]; }
    VkImageLayout& layout(uint32_t idx) noexcept { return _layouts[idx]; }
    VkSemaphore renderFinishedSem(uint32_t idx) const noexcept { return _renderFinishedSems[idx]; }

private:
    void destroy() {
        for (auto s : _renderFinishedSems) vkDestroySemaphore(_device, s, nullptr);
        _renderFinishedSems.clear();
        for (auto v : _views) vkDestroyImageView(_device, v, nullptr);
        _views.clear();
        _images.clear();
        _layouts.clear();
        if (_swapchain) {
            vkDestroySwapchainKHR(_device, _swapchain, nullptr);
            _swapchain = VK_NULL_HANDLE;
        }
    }

    // Callers guarantee the device is idle. The previous swapchain is handed to the driver as
    // oldSwapchain and destroyed (with its per-image views and present semaphores) only after the
    // replacement exists; a zero-sized surface (minimized) keeps the current swapchain.
    void create(uint32_t w, uint32_t h, bool vsync) {
        VkSurfaceCapabilitiesKHR caps{};
        vkCheck(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(_phys, _surface, &caps),
                "vkGetPhysicalDeviceSurfaceCapabilitiesKHR");

        VkExtent2D extent = caps.currentExtent;
        if (extent.width == UINT32_MAX) {
            extent = {std::clamp(w, caps.minImageExtent.width, caps.maxImageExtent.width),
                      std::clamp(h, caps.minImageExtent.height, caps.maxImageExtent.height)};
        }
        if (extent.width == 0 || extent.height == 0) {
            if (!_swapchain) throw std::runtime_error("Vulkan surface has zero extent at startup");
            return;
        }

        uint32_t fmtCount = 0;
        vkGetPhysicalDeviceSurfaceFormatsKHR(_phys, _surface, &fmtCount, nullptr);
        if (fmtCount == 0) throw std::runtime_error("Vulkan surface reports no formats");
        std::vector<VkSurfaceFormatKHR> fmts(fmtCount);
        vkGetPhysicalDeviceSurfaceFormatsKHR(_phys, _surface, &fmtCount, fmts.data());

        VkSurfaceFormatKHR chosen = fmts[0];
        for (const auto& f : fmts) {
            if (f.format == VK_FORMAT_B8G8R8A8_UNORM && f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
                chosen = f;
                break;
            }
        }
        if (chosen.format != VK_FORMAT_B8G8R8A8_UNORM) {
            for (const auto& f : fmts) {
                if (f.format == VK_FORMAT_R8G8B8A8_UNORM) { chosen = f; break; }
            }
        }
        uint32_t pmCount = 0;
        vkGetPhysicalDeviceSurfacePresentModesKHR(_phys, _surface, &pmCount, nullptr);
        std::vector<VkPresentModeKHR> pms(pmCount);
        vkGetPhysicalDeviceSurfacePresentModesKHR(_phys, _surface, &pmCount, pms.data());

        VkPresentModeKHR chosenPm = VK_PRESENT_MODE_FIFO_KHR;
        if (!vsync) {
            for (auto pm : pms) {
                if (pm == VK_PRESENT_MODE_IMMEDIATE_KHR) { chosenPm = pm; break; }
                if (pm == VK_PRESENT_MODE_MAILBOX_KHR)   { chosenPm = pm; }
            }
        }

        uint32_t imgCount = std::max(caps.minImageCount + 1, 3u);
        if (caps.maxImageCount > 0 && imgCount > caps.maxImageCount) imgCount = caps.maxImageCount;

        VkSwapchainCreateInfoKHR ci{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
        ci.surface = _surface;
        ci.minImageCount = imgCount;
        ci.imageFormat = chosen.format;
        ci.imageColorSpace = chosen.colorSpace;
        ci.imageExtent = extent;
        ci.imageArrayLayers = 1;
        ci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        ci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
        ci.preTransform = caps.currentTransform;
        ci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
        ci.presentMode = chosenPm;
        ci.clipped = VK_TRUE;
        ci.oldSwapchain = _swapchain;

        VkSwapchainKHR newSwapchain = VK_NULL_HANDLE;
        vkCheck(vkCreateSwapchainKHR(_device, &ci, nullptr, &newSwapchain), "vkCreateSwapchainKHR");
        destroy();
        _swapchain = newSwapchain;
        _vkFormat = chosen.format;
        _extent = extent;
        _vsync = vsync;

        uint32_t realCount = 0;
        vkGetSwapchainImagesKHR(_device, _swapchain, &realCount, nullptr);
        _images.resize(realCount);
        vkGetSwapchainImagesKHR(_device, _swapchain, &realCount, _images.data());
        _layouts.assign(realCount, VK_IMAGE_LAYOUT_UNDEFINED);
        _views.resize(realCount);
        _renderFinishedSems.resize(realCount);

        VkSemaphoreCreateInfo sci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        for (uint32_t i = 0; i < realCount; ++i) {
            VkImageViewCreateInfo ivci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
            ivci.image = _images[i];
            ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
            ivci.format = _vkFormat;
            ivci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            vkCheck(vkCreateImageView(_device, &ivci, nullptr, &_views[i]), "vkCreateImageView(swapchain)");
            vkCheck(vkCreateSemaphore(_device, &sci, nullptr, &_renderFinishedSems[i]), "vkCreateSemaphore(present)");
        }

        if (_imguiInitialized) {
            ImGui_ImplVulkan_SetMinImageCount(realCount);
        }
    }

    VkPhysicalDevice _phys;
    VkDevice _device;
    VkSurfaceKHR _surface;
    VkSwapchainKHR _swapchain = VK_NULL_HANDLE;
    VkFormat _vkFormat = VK_FORMAT_B8G8R8A8_UNORM;
    VkExtent2D _extent{1, 1};
    bool _vsync = true;
    std::vector<VkImage> _images;
    std::vector<VkImageView> _views;
    std::vector<VkImageLayout> _layouts;
    std::vector<VkSemaphore> _renderFinishedSems;

public:
    bool _imguiInitialized = false;
};

class VulkanCommandList final : public ICommandList {
public:
    VulkanCommandList(VkDevice dev, VulkanSwapchain* sc, VkPipelineLayout pipeLayout,
                      VkDescriptorSet* sceneSets, VkDescriptorSet* postSets,
                      VulkanBuffer** uniformRings, size_t minUboAlign,
                      VkSampler linSamp, VkSampler nearSamp, VkQueryPool timestampPool,
                      std::vector<std::string>& barrierLog, std::vector<std::string>& validationLog)
        : _device(dev), _swapchain(sc), _pipeLayout(pipeLayout),
          _sceneSets(sceneSets), _postSets(postSets), _uniformRings(uniformRings), _minUboAlign(minUboAlign),
          _linSamp(linSamp), _nearSamp(nearSamp), _timestampPool(timestampPool),
          _barrierLog(barrierLog), _validationLog(validationLog) {}

    void reset(VkCommandBuffer cmd, uint32_t frameSlot, uint32_t swapImgIdx) {
        _cmd = cmd;
        _frameSlot = frameSlot;
        _swapImgIdx = swapImgIdx;
        _uniformOffset = 0;
        _boundPassKind = ShaderPassKind::Scene;
    }

    void begin() override {
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vkCheck(vkBeginCommandBuffer(_cmd, &bi), "vkBeginCommandBuffer");
        if (_timestampPool) {
            vkCmdResetQueryPool(_cmd, _timestampPool, _frameSlot * 2, 2);
            vkCmdWriteTimestamp(_cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, _timestampPool, _frameSlot * 2);
        }
    }

    void end() override {
        if (_timestampPool) {
            vkCmdWriteTimestamp(_cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, _timestampPool, _frameSlot * 2 + 1);
        }
        vkCheck(vkEndCommandBuffer(_cmd), "vkEndCommandBuffer");
    }

    void barrier(ITexture* texture, ResourceState before, ResourceState after, const char* label) override {
        VkImage img = VK_NULL_HANDLE;
        VkImageLayout oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT;

        if (texture) {
            auto* vt = static_cast<VulkanTexture*>(texture);
            img = vt->image();
            oldLayout = vt->currentLayout;
            if (vt->desc().format == TextureFormat::Depth32F) aspect = VK_IMAGE_ASPECT_DEPTH_BIT;
            if (oldLayout != VK_IMAGE_LAYOUT_UNDEFINED && oldLayout != toVkLayout(before)) {
                _validationLog.push_back(std::string("[Barrier Mismatch] ") + (label ? label : "") +
                                         " declared before=" + toString(before));
            }
            vt->currentLayout = toVkLayout(after);
        } else {
            img = _swapchain->image(_swapImgIdx);
            oldLayout = _swapchain->layout(_swapImgIdx);
            _swapchain->layout(_swapImgIdx) = toVkLayout(after);
        }

        VkImageLayout newLayout = toVkLayout(after);
        // Preserve DepthWrite->DepthWrite WAW barrier across frames
        if (oldLayout == newLayout && before == after && after != ResourceState::DepthWrite) return;

        VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
        b.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        b.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT | VK_ACCESS_2_MEMORY_READ_BIT;
        b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        b.dstAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT | VK_ACCESS_2_MEMORY_READ_BIT;
        b.oldLayout = oldLayout;
        b.newLayout = newLayout;
        b.image = img;
        b.subresourceRange = {aspect, 0, 1, 0, 1};

        VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        dep.imageMemoryBarrierCount = 1;
        dep.pImageMemoryBarriers = &b;
        vkCmdPipelineBarrier2(_cmd, &dep);

        std::string msg = "[Vulkan Sync2] ";
        if (label && label[0]) { msg += label; msg += ": "; }
        msg += toString(before);
        msg += " -> ";
        msg += toString(after);
        _barrierLog.push_back(std::move(msg));
    }

    void beginRenderPass(const RenderPassDesc& desc) override {
        VkRenderingAttachmentInfo colorAtt{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        colorAtt.imageView = desc.colorTarget
            ? static_cast<VulkanTexture*>(desc.colorTarget)->view()
            : _swapchain->view(_swapImgIdx);
        colorAtt.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        colorAtt.loadOp = desc.clearColor ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
        colorAtt.storeOp = desc.resolveTarget ? VK_ATTACHMENT_STORE_OP_DONT_CARE : VK_ATTACHMENT_STORE_OP_STORE;
        colorAtt.clearValue.color = {{desc.clearValue.r, desc.clearValue.g, desc.clearValue.b, desc.clearValue.a}};

        if (desc.resolveTarget) {
            auto* rt = static_cast<VulkanTexture*>(desc.resolveTarget);
            if (rt->currentLayout != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL) {
                barrier(rt, ResourceState::ShaderRead, ResourceState::RenderTarget, "ResolveDst");
            }
            colorAtt.resolveMode = VK_RESOLVE_MODE_AVERAGE_BIT;
            colorAtt.resolveImageView = rt->view();
            colorAtt.resolveImageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        }

        VkRenderingAttachmentInfo depthAtt{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        if (desc.depthTarget) {
            depthAtt.imageView = static_cast<VulkanTexture*>(desc.depthTarget)->view();
            depthAtt.imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
            depthAtt.loadOp = desc.clearDepth ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
            depthAtt.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
            depthAtt.clearValue.depthStencil = {desc.clearDepthValue, 0};
        }

        VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
        ri.renderArea = {{0, 0}, {desc.width, desc.height}};
        ri.layerCount = 1;
        ri.colorAttachmentCount = 1;
        ri.pColorAttachments = &colorAtt;
        if (desc.depthTarget) ri.pDepthAttachment = &depthAtt;

        vkCmdBeginRendering(_cmd, &ri);
    }

    void endRenderPass() override {
        vkCmdEndRendering(_cmd);
    }

    void setViewport(float x, float y, float w, float h) override {
        // Negative viewport height for Y-axis parity with Metal/DX12
        VkViewport vp{x, y + h, w, -h, 0.0f, 1.0f};
        vkCmdSetViewport(_cmd, 0, 1, &vp);
    }

    void setScissor(uint32_t x, uint32_t y, uint32_t w, uint32_t h) override {
        VkRect2D sc{{static_cast<int32_t>(x), static_cast<int32_t>(y)}, {w, h}};
        vkCmdSetScissor(_cmd, 0, 1, &sc);
    }

    void setPipeline(IPipelineState* pipeline) override {
        auto* vp = static_cast<VulkanPipeline*>(pipeline);
        _boundPassKind = vp->desc().passKind;
        vkCmdBindPipeline(_cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, vp->handle());
    }

    void setVertexBuffer(IBuffer* buffer) override {
        VkBuffer b = static_cast<VulkanBuffer*>(buffer)->handle();
        VkDeviceSize off = 0;
        vkCmdBindVertexBuffers(_cmd, 0, 1, &b, &off);
    }

    void setIndexBuffer(IBuffer* buffer) override {
        VkBuffer b = static_cast<VulkanBuffer*>(buffer)->handle();
        vkCmdBindIndexBuffer(_cmd, b, 0, VK_INDEX_TYPE_UINT16);
    }

    void setUniform(const void* data, size_t size) override {
        if (size > kUniformRange) {
            throw std::runtime_error("Vulkan setUniform: " + std::to_string(size) +
                                     " bytes exceeds the descriptor range of " + std::to_string(kUniformRange));
        }
        size_t aligned = (size + _minUboAlign - 1) & ~(_minUboAlign - 1);
        // Wrapping would overwrite uniforms of earlier draws the GPU has not consumed yet.
        if (_uniformOffset + aligned > kUniformRingSize) {
            throw std::runtime_error("Vulkan uniform ring exhausted for this frame (64 KiB); raise kUniformRingSize");
        }
        uint32_t dynOffset = static_cast<uint32_t>(_uniformOffset);
        std::memcpy(static_cast<char*>(_uniformRings[_frameSlot]->mapped()) + dynOffset, data, size);
        _uniformOffset += aligned;

        VkDescriptorSet set = (_boundPassKind == ShaderPassKind::Scene) ? _sceneSets[_frameSlot] : _postSets[_frameSlot];
        vkCmdBindDescriptorSets(_cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, _pipeLayout,
                                0, 1, &set, 1, &dynOffset);
    }

    void setTexture(ITexture* texture, SamplerKind sampler) override {
        // Updates dedicated Pass 2 descriptor set BEFORE it is bound by Pass 2 setUniform()
        auto* vt = static_cast<VulkanTexture*>(texture);
        VkDescriptorImageInfo ii{};
        ii.sampler = (sampler == SamplerKind::NearestClamp) ? _nearSamp : _linSamp;
        ii.imageView = vt->view();
        ii.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

        VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        w.dstSet = _postSets[_frameSlot];
        w.dstBinding = 1;
        w.descriptorCount = 1;
        w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        w.pImageInfo = &ii;
        vkUpdateDescriptorSets(_device, 1, &w, 0, nullptr);
    }

    void drawIndexed(uint32_t indexCount) override {
        vkCmdDrawIndexed(_cmd, indexCount, 1, 0, 0, 0);
    }

    void drawFullscreenTriangle() override {
        vkCmdDraw(_cmd, 3, 1, 0, 0);
    }

    void renderImGui() override {
        ImDrawData* drawData = ImGui::GetDrawData();
        if (drawData) {
            ImGui_ImplVulkan_RenderDrawData(drawData, _cmd);
        }
    }

    void* native() noexcept override { return _cmd; }

private:
    VkDevice _device;
    VulkanSwapchain* _swapchain;
    VkPipelineLayout _pipeLayout;
    VkDescriptorSet* _sceneSets;
    VkDescriptorSet* _postSets;
    VulkanBuffer** _uniformRings;
    size_t _minUboAlign;
    VkSampler _linSamp;
    VkSampler _nearSamp;
    VkQueryPool _timestampPool = VK_NULL_HANDLE;
    std::vector<std::string>& _barrierLog;
    std::vector<std::string>& _validationLog;
    VkCommandBuffer _cmd = VK_NULL_HANDLE;
    uint32_t _frameSlot = 0;
    uint32_t _swapImgIdx = 0;
    size_t _uniformOffset = 0;
    ShaderPassKind _boundPassKind = ShaderPassKind::Scene;
};

class VulkanDevice final : public IDevice {
public:
    VulkanDevice(SDL_Window* window, const DeviceOptions& options) : _window(window) {
        VkApplicationInfo appInfo{VK_STRUCTURE_TYPE_APPLICATION_INFO};
        appInfo.pApplicationName = "SemanticRhiCube";
        appInfo.apiVersion = VK_API_VERSION_1_3;

        Uint32 sdlExtCount = 0;
        const char* const* sdlExts = SDL_Vulkan_GetInstanceExtensions(&sdlExtCount);
        std::vector<const char*> exts(sdlExts, sdlExts + sdlExtCount);
#ifdef __APPLE__
        exts.push_back(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME);
#endif

        // The layer is optional: without the Vulkan SDK installed the app still runs, only without it.
        std::vector<const char*> layers;
        if (options.validation && hasInstanceLayer(kValidationLayer) &&
            hasInstanceExtension(VK_EXT_DEBUG_UTILS_EXTENSION_NAME)) {
            layers.push_back(kValidationLayer);
            exts.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
            _validationActive = true;
        } else if (options.validation) {
            SDL_Log("Vulkan validation requested but %s is not installed; continuing without it.", kValidationLayer);
        }

        VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
        ici.pApplicationInfo = &appInfo;
        ici.enabledExtensionCount = static_cast<uint32_t>(exts.size());
        ici.ppEnabledExtensionNames = exts.data();
        ici.enabledLayerCount = static_cast<uint32_t>(layers.size());
        ici.ppEnabledLayerNames = layers.data();
#ifdef __APPLE__
        ici.flags |= VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
#endif
        vkCheck(vkCreateInstance(&ici, nullptr, &_instance), "vkCreateInstance (requires a Vulkan 1.3 loader/driver)");
        if (_validationActive) createDebugMessenger();

        if (!SDL_Vulkan_CreateSurface(_window, _instance, nullptr, &_surface)) {
            throw std::runtime_error(std::string("SDL_Vulkan_CreateSurface failed: ") + SDL_GetError());
        }

        selectPhysicalDevice();

        float prio = 1.0f;
        VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
        qci.queueFamilyIndex = _qFamily;
        qci.queueCount = 1;
        qci.pQueuePriorities = &prio;

        std::vector<const char*> devExts = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
        if (_hasPortabilitySubset) devExts.push_back("VK_KHR_portability_subset");

        VkPhysicalDeviceFeatures supported{};
        vkGetPhysicalDeviceFeatures(_phys, &supported);
        _supportsWireframe = (supported.fillModeNonSolid == VK_TRUE);
        VkPhysicalDeviceFeatures feats{};
        feats.fillModeNonSolid = supported.fillModeNonSolid;

        VkPhysicalDeviceVulkan13Features f13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
        f13.synchronization2 = VK_TRUE;
        f13.dynamicRendering = VK_TRUE;

        VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
        dci.pNext = &f13;
        dci.queueCreateInfoCount = 1;
        dci.pQueueCreateInfos = &qci;
        dci.enabledExtensionCount = static_cast<uint32_t>(devExts.size());
        dci.ppEnabledExtensionNames = devExts.data();
        dci.pEnabledFeatures = &feats;

        vkCheck(vkCreateDevice(_phys, &dci, nullptr, &_device), "vkCreateDevice");
        vkGetDeviceQueue(_device, _qFamily, 0, &_queue);

        int w = 0, h = 0;
        SDL_GetWindowSizeInPixels(_window, &w, &h);
        _swapchain = std::make_unique<VulkanSwapchain>(_phys, _device, _surface,
                                                       static_cast<uint32_t>(w), static_cast<uint32_t>(h));

        VkCommandPoolCreateInfo cpci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        cpci.queueFamilyIndex = _qFamily;
        vkCheck(vkCreateCommandPool(_device, &cpci, nullptr, &_cmdPool), "vkCreateCommandPool");

        VkCommandBufferAllocateInfo cbai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        cbai.commandPool = _cmdPool;
        cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cbai.commandBufferCount = kMaxFramesInFlight;
        vkCheck(vkAllocateCommandBuffers(_device, &cbai, _cmdBufs.data()), "vkAllocateCommandBuffers");

        VkSemaphoreCreateInfo sci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        for (uint32_t i = 0; i < kMaxFramesInFlight; ++i) {
            vkCheck(vkCreateSemaphore(_device, &sci, nullptr, &_imgAvailSems[i]), "vkCreateSemaphore");
            vkCheck(vkCreateFence(_device, &fci, nullptr, &_inFlightFences[i]), "vkCreateFence");
        }

        // Fixed Descriptor Set Layout: binding 0 = dynamic UBO, binding 1 = combined image sampler
        std::array<VkDescriptorSetLayoutBinding, 2> bindings{};
        bindings[0] = {0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
        bindings[1] = {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};

        VkDescriptorSetLayoutCreateInfo dslci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        dslci.bindingCount = static_cast<uint32_t>(bindings.size());
        dslci.pBindings = bindings.data();
        vkCheck(vkCreateDescriptorSetLayout(_device, &dslci, nullptr, &_dsLayout), "vkCreateDescriptorSetLayout");

        VkPipelineLayoutCreateInfo plci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        plci.setLayoutCount = 1;
        plci.pSetLayouts = &_dsLayout;
        vkCheck(vkCreatePipelineLayout(_device, &plci, nullptr, &_pipeLayout), "vkCreatePipelineLayout");

        std::array<VkDescriptorPoolSize, 2> poolSizes = {{
            {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, kMaxFramesInFlight * 2},
            {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kMaxFramesInFlight * 4}
        }};
        VkDescriptorPoolCreateInfo dpci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        dpci.maxSets = kMaxFramesInFlight * 2;
        dpci.poolSizeCount = static_cast<uint32_t>(poolSizes.size());
        dpci.pPoolSizes = poolSizes.data();
        vkCheck(vkCreateDescriptorPool(_device, &dpci, nullptr, &_dsPool), "vkCreateDescriptorPool");

        std::array<VkDescriptorSetLayout, kMaxFramesInFlight> layouts;
        layouts.fill(_dsLayout);
        VkDescriptorSetAllocateInfo dsai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        dsai.descriptorPool = _dsPool;
        dsai.descriptorSetCount = kMaxFramesInFlight;
        dsai.pSetLayouts = layouts.data();
        vkCheck(vkAllocateDescriptorSets(_device, &dsai, _sceneSets.data()), "vkAllocateDescriptorSets(scene)");
        vkCheck(vkAllocateDescriptorSets(_device, &dsai, _postSets.data()), "vkAllocateDescriptorSets(post)");

        for (uint32_t i = 0; i < kMaxFramesInFlight; ++i) {
            auto ub = createHostBuffer(VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, kUniformRingSize);
            _uniformRingPtrs[i] = ub.get();
            _uniformRings[i] = std::move(ub);

            VkDescriptorBufferInfo bi{_uniformRingPtrs[i]->handle(), 0, kUniformRange};
            std::array<VkWriteDescriptorSet, 2> ws{};
            ws[0] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            ws[0].dstSet = _sceneSets[i];
            ws[0].dstBinding = 0;
            ws[0].descriptorCount = 1;
            ws[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
            ws[0].pBufferInfo = &bi;
            ws[1] = ws[0];
            ws[1].dstSet = _postSets[i];
            vkUpdateDescriptorSets(_device, 2, ws.data(), 0, nullptr);
        }

        // Fixed samplers
        VkSamplerCreateInfo smci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        smci.magFilter = VK_FILTER_LINEAR;
        smci.minFilter = VK_FILTER_LINEAR;
        smci.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        smci.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        smci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        vkCheck(vkCreateSampler(_device, &smci, nullptr, &_linSampler), "vkCreateSampler(linear)");
        smci.magFilter = VK_FILTER_NEAREST;
        smci.minFilter = VK_FILTER_NEAREST;
        vkCheck(vkCreateSampler(_device, &smci, nullptr, &_nearSampler), "vkCreateSampler(nearest)");

        // Shader modules
        _sceneVertMod = createShaderModule("scene.vert.spv");
        _sceneFragMod = createShaderModule("scene.frag.spv");
        _postVertMod  = createShaderModule("post.vert.spv");
        _postFragMod  = createShaderModule("post.frag.spv");

        if (_physProps.limits.timestampPeriod > 0.0f) {
            uint32_t qCount = 0;
            vkGetPhysicalDeviceQueueFamilyProperties(_phys, &qCount, nullptr);
            std::vector<VkQueueFamilyProperties> qProps(qCount);
            vkGetPhysicalDeviceQueueFamilyProperties(_phys, &qCount, qProps.data());
            if (_qFamily < qCount && qProps[_qFamily].timestampValidBits > 0) {
                VkQueryPoolCreateInfo qpci{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
                qpci.queryType = VK_QUERY_TYPE_TIMESTAMP;
                qpci.queryCount = kMaxFramesInFlight * 2;
                if (vkCreateQueryPool(_device, &qpci, nullptr, &_timestampPool) != VK_SUCCESS) {
                    _timestampPool = VK_NULL_HANDLE;
                }
            }
        }

        size_t minAlign = std::max<size_t>(256, static_cast<size_t>(_physProps.limits.minUniformBufferOffsetAlignment));
        _cmdList = std::make_unique<VulkanCommandList>(
            _device, _swapchain.get(), _pipeLayout, _sceneSets.data(), _postSets.data(), _uniformRingPtrs.data(),
            minAlign, _linSampler, _nearSampler, _timestampPool, _barrierLog, _validationLog);

        // ImGui Vulkan init
        VkDescriptorPoolSize imguiPoolSizes[] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 64}};
        VkDescriptorPoolCreateInfo idpci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        idpci.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
        idpci.maxSets = 64;
        idpci.poolSizeCount = 1;
        idpci.pPoolSizes = imguiPoolSizes;
        vkCheck(vkCreateDescriptorPool(_device, &idpci, nullptr, &_imguiPool), "vkCreateDescriptorPool(imgui)");

        ImGui_ImplSDL3_InitForVulkan(_window);
        ImGui_ImplVulkan_InitInfo initInfo{};
        initInfo.Instance = _instance;
        initInfo.PhysicalDevice = _phys;
        initInfo.Device = _device;
        initInfo.QueueFamily = _qFamily;
        initInfo.Queue = _queue;
        initInfo.DescriptorPool = _imguiPool;
        initInfo.MinImageCount = _swapchain->imageCount();
        initInfo.ImageCount = _swapchain->imageCount();
        initInfo.MSAASamples = VK_SAMPLE_COUNT_1_BIT;
        initInfo.UseDynamicRendering = true;
        VkFormat colorFmt = _swapchain->vkFormat();
        initInfo.PipelineRenderingCreateInfo = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
        initInfo.PipelineRenderingCreateInfo.colorAttachmentCount = 1;
        initInfo.PipelineRenderingCreateInfo.pColorAttachmentFormats = &colorFmt;
        ImGui_ImplVulkan_Init(&initInfo);
        _swapchain->_imguiInitialized = true;
    }

    ~VulkanDevice() override {
        waitIdle();
        ImGui_ImplVulkan_Shutdown();
        ImGui_ImplSDL3_Shutdown();
        vkDestroyDescriptorPool(_device, _imguiPool, nullptr);
        vkDestroyShaderModule(_device, _sceneVertMod, nullptr);
        vkDestroyShaderModule(_device, _sceneFragMod, nullptr);
        vkDestroyShaderModule(_device, _postVertMod, nullptr);
        vkDestroyShaderModule(_device, _postFragMod, nullptr);
        vkDestroySampler(_device, _linSampler, nullptr);
        vkDestroySampler(_device, _nearSampler, nullptr);
        for (auto& u : _uniformRings) u.reset();
        vkDestroyDescriptorPool(_device, _dsPool, nullptr);
        vkDestroyPipelineLayout(_device, _pipeLayout, nullptr);
        vkDestroyDescriptorSetLayout(_device, _dsLayout, nullptr);
        for (uint32_t i = 0; i < kMaxFramesInFlight; ++i) {
            vkDestroySemaphore(_device, _imgAvailSems[i], nullptr);
            vkDestroyFence(_device, _inFlightFences[i], nullptr);
        }
        if (_timestampPool) vkDestroyQueryPool(_device, _timestampPool, nullptr);
        vkDestroyCommandPool(_device, _cmdPool, nullptr);
        _swapchain.reset();
        vkDestroyDevice(_device, nullptr);
        vkDestroySurfaceKHR(_instance, _surface, nullptr);
        if (_debugMessenger) {
            auto destroyFn = reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(
                vkGetInstanceProcAddr(_instance, "vkDestroyDebugUtilsMessengerEXT"));
            if (destroyFn) destroyFn(_instance, _debugMessenger, nullptr);
        }
        vkDestroyInstance(_instance, nullptr);
    }

    AdapterInfo adapterInfo() const override {
        AdapterInfo info;
        info.backendName = "Vulkan 1.3 (Sync2 + Dynamic Rendering)";
        info.deviceName = _physProps.deviceName;
        info.memoryTopology = "Host-Visible Coherent Buffers + Device-Local Images";
        info.barrierModel = "Explicit VkImageMemoryBarrier2 (Sync2)";
        info.supportsValidationPanel = true;
        info.validationLayerActive = _validationActive;
        info.supportsWireframe = _supportsWireframe;
        info.maxTextureSize = _physProps.limits.maxImageDimension2D;
        return info;
    }

    ISwapchain* swapchain() noexcept override { return _swapchain.get(); }

    std::unique_ptr<IBuffer> createBuffer(BufferUsage usage, const void* initialData, size_t size) override {
        VkBufferUsageFlags flags = (usage == BufferUsage::Vertex) ? VK_BUFFER_USAGE_VERTEX_BUFFER_BIT
                                 : (usage == BufferUsage::Index)  ? VK_BUFFER_USAGE_INDEX_BUFFER_BIT
                                                                  : VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
        auto buf = createHostBuffer(flags, size);
        if (initialData) std::memcpy(buf->mapped(), initialData, size);
        return buf;
    }

    std::unique_ptr<ITexture> createTexture(const TextureDesc& desc) override {
        VkImageCreateInfo ici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ici.imageType = VK_IMAGE_TYPE_2D;
        ici.format = toVkFormat(desc.format);
        ici.extent = {desc.width, desc.height, 1};
        ici.mipLevels = 1;
        ici.arrayLayers = 1;
        ici.samples = (desc.sampleCount == 4) ? VK_SAMPLE_COUNT_4_BIT : VK_SAMPLE_COUNT_1_BIT;
        ici.tiling = VK_IMAGE_TILING_OPTIMAL;
        VkImageUsageFlags usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
        if (desc.format != TextureFormat::Depth32F) {
            usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
            if (desc.shaderRead) usage |= VK_IMAGE_USAGE_SAMPLED_BIT;
        }
        ici.usage = usage;

        VkImage img = VK_NULL_HANDLE;
        vkCheck(vkCreateImage(_device, &ici, nullptr, &img), "vkCreateImage");

        VkMemoryRequirements mr{};
        vkGetImageMemoryRequirements(_device, img, &mr);
        VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        mai.allocationSize = mr.size;
        mai.memoryTypeIndex = findMemoryType(_phys, mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);

        VkDeviceMemory mem = VK_NULL_HANDLE;
        vkCheck(vkAllocateMemory(_device, &mai, nullptr, &mem), "vkAllocateMemory(image)");
        vkCheck(vkBindImageMemory(_device, img, mem, 0), "vkBindImageMemory");

        VkImageViewCreateInfo ivci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        ivci.image = img;
        ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        ivci.format = ici.format;
        ivci.subresourceRange = {
            static_cast<VkImageAspectFlags>((desc.format == TextureFormat::Depth32F) ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT),
            0, 1, 0, 1
        };
        VkImageView view = VK_NULL_HANDLE;
        vkCheck(vkCreateImageView(_device, &ivci, nullptr, &view), "vkCreateImageView");
        return std::make_unique<VulkanTexture>(_device, img, mem, view, desc);
    }

    std::unique_ptr<IPipelineState> createPipeline(const PipelineDesc& desc) override {
        std::array<VkPipelineShaderStageCreateInfo, 2> stages{};
        stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
        stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
        stages[0].module = (desc.passKind == ShaderPassKind::Scene) ? _sceneVertMod : _postVertMod;
        stages[0].pName = "main";
        stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
        stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[1].module = (desc.passKind == ShaderPassKind::Scene) ? _sceneFragMod : _postFragMod;
        stages[1].pName = "main";

        VkVertexInputBindingDescription vbind{0, sizeof(Vertex), VK_VERTEX_INPUT_RATE_VERTEX};
        std::array<VkVertexInputAttributeDescription, 3> vattrs = {{
            {0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(Vertex, position)},
            {1, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(Vertex, normal)},
            {2, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(Vertex, color)}
        }};
        VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        if (desc.passKind == ShaderPassKind::Scene) {
            vi.vertexBindingDescriptionCount = 1;
            vi.pVertexBindingDescriptions = &vbind;
            vi.vertexAttributeDescriptionCount = static_cast<uint32_t>(vattrs.size());
            vi.pVertexAttributeDescriptions = vattrs.data();
        }

        VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

        VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        vp.viewportCount = 1;
        vp.scissorCount = 1;

        VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        rs.polygonMode = (desc.fillMode == FillMode::Wireframe && _supportsWireframe)
            ? VK_POLYGON_MODE_LINE : VK_POLYGON_MODE_FILL;
        rs.cullMode = toVkCull(desc.cullMode);
        rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
        rs.lineWidth = 1.0f;

        VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        ms.rasterizationSamples = (desc.sampleCount == 4) ? VK_SAMPLE_COUNT_4_BIT : VK_SAMPLE_COUNT_1_BIT;

        VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
        ds.depthTestEnable = (desc.hasDepth && desc.depthTest) ? VK_TRUE : VK_FALSE;
        ds.depthWriteEnable = (desc.hasDepth && desc.depthTest && desc.depthWrite) ? VK_TRUE : VK_FALSE;
        ds.depthCompareOp = VK_COMPARE_OP_LESS;

        VkPipelineColorBlendAttachmentState cba{};
        cba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
        if (desc.blendEnable) {
            cba.blendEnable = VK_TRUE;
            cba.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
            cba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            cba.colorBlendOp = VK_BLEND_OP_ADD;
            cba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            cba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            cba.alphaBlendOp = VK_BLEND_OP_ADD;
        }
        VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        cb.attachmentCount = 1;
        cb.pAttachments = &cba;

        std::array<VkDynamicState, 2> dynStates = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo dyn{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        dyn.dynamicStateCount = static_cast<uint32_t>(dynStates.size());
        dyn.pDynamicStates = dynStates.data();

        VkFormat colorFmt = (desc.passKind == ShaderPassKind::PostProcess)
            ? _swapchain->vkFormat() : toVkFormat(desc.colorFormat);
        VkPipelineRenderingCreateInfo prci{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
        prci.colorAttachmentCount = 1;
        prci.pColorAttachmentFormats = &colorFmt;
        if (desc.hasDepth) prci.depthAttachmentFormat = toVkFormat(desc.depthFormat);

        VkGraphicsPipelineCreateInfo gpci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        gpci.pNext = &prci;
        gpci.stageCount = static_cast<uint32_t>(stages.size());
        gpci.pStages = stages.data();
        gpci.pVertexInputState = &vi;
        gpci.pInputAssemblyState = &ia;
        gpci.pViewportState = &vp;
        gpci.pRasterizationState = &rs;
        gpci.pMultisampleState = &ms;
        gpci.pDepthStencilState = &ds;
        gpci.pColorBlendState = &cb;
        gpci.pDynamicState = &dyn;
        gpci.layout = _pipeLayout;

        VkPipeline pipe = VK_NULL_HANDLE;
        vkCheck(vkCreateGraphicsPipelines(_device, VK_NULL_HANDLE, 1, &gpci, nullptr, &pipe), "vkCreateGraphicsPipelines");
        return std::make_unique<VulkanPipeline>(_device, pipe, desc);
    }

    void setMaxInFlight(int count) override {
        count = std::clamp(count, 1, static_cast<int>(kMaxFramesInFlight));
        if (count == _maxInFlight) return;
        waitIdle();
        _maxInFlight = count;
        _frameSlot = 0;
    }

    int maxInFlight() const noexcept override { return _maxInFlight; }
    void waitIdle() override { vkDeviceWaitIdle(_device); }

    ICommandList* beginFrame() override {
        vkCheck(vkWaitForFences(_device, 1, &_inFlightFences[_frameSlot], VK_TRUE, UINT64_MAX), "vkWaitForFences");
        if (_timestampPool && _slotHasTimestamp[_frameSlot]) {
            uint64_t ts[2] = {};
            if (vkGetQueryPoolResults(_device, _timestampPool, _frameSlot * 2, 2,
                                      sizeof(ts), ts, sizeof(uint64_t),
                                      VK_QUERY_RESULT_64_BIT) == VK_SUCCESS && ts[1] >= ts[0]) {
                _lastGpuFrameMs = static_cast<double>(ts[1] - ts[0]) *
                                  static_cast<double>(_physProps.limits.timestampPeriod) * 1e-6;
            }
        }
        VkResult r = vkAcquireNextImageKHR(_device, _swapchain->handle(), UINT64_MAX,
                                           _imgAvailSems[_frameSlot], VK_NULL_HANDLE, &_currentSwapImg);
        if (r == VK_ERROR_OUT_OF_DATE_KHR) {
            // Nothing was signaled; recreate and skip this frame (the app re-syncs its targets).
            recreateSwapchainFromWindow();
            return nullptr;
        }
        if (r != VK_SUBOPTIMAL_KHR) vkCheck(r, "vkAcquireNextImageKHR"); // e.g. SURFACE_LOST, DEVICE_LOST
        vkResetFences(_device, 1, &_inFlightFences[_frameSlot]);
        vkResetCommandBuffer(_cmdBufs[_frameSlot], 0);
        _barrierLog.clear();
        _cmdList->reset(_cmdBufs[_frameSlot], _frameSlot, _currentSwapImg);
        return _cmdList.get();
    }

    void endFrameAndPresent() override {
        VkSemaphore waitSem = _imgAvailSems[_frameSlot];
        VkSemaphore sigSem  = _swapchain->renderFinishedSem(_currentSwapImg);
        VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;

        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        si.waitSemaphoreCount = 1;
        si.pWaitSemaphores = &waitSem;
        si.pWaitDstStageMask = &waitStage;
        si.commandBufferCount = 1;
        si.pCommandBuffers = &_cmdBufs[_frameSlot];
        si.signalSemaphoreCount = 1;
        si.pSignalSemaphores = &sigSem;
        vkCheck(vkQueueSubmit(_queue, 1, &si, _inFlightFences[_frameSlot]), "vkQueueSubmit");
        if (_timestampPool) _slotHasTimestamp[_frameSlot] = true;

        VkSwapchainKHR sc = _swapchain->handle();
        VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
        pi.waitSemaphoreCount = 1;
        pi.pWaitSemaphores = &sigSem;
        pi.swapchainCount = 1;
        pi.pSwapchains = &sc;
        pi.pImageIndices = &_currentSwapImg;
        VkResult pr = vkQueuePresentKHR(_queue, &pi);
        _frameSlot = (_frameSlot + 1) % static_cast<uint32_t>(_maxInFlight);
        if (pr == VK_ERROR_OUT_OF_DATE_KHR || pr == VK_SUBOPTIMAL_KHR) {
            recreateSwapchainFromWindow();
        } else {
            vkCheck(pr, "vkQueuePresentKHR");
        }
    }

    void beginImGuiFrame() override {
        ImGui_ImplVulkan_NewFrame();
        ImGui_ImplSDL3_NewFrame();
        ImGui::NewFrame();
    }

    double lastGpuFrameMs() const noexcept override { return _lastGpuFrameMs; }
    std::vector<std::string> consumeBarrierLog() override { return _barrierLog; }
    std::vector<std::string> consumeValidationLog() override {
        auto out = std::move(_validationLog);
        _validationLog.clear();
        std::lock_guard<std::mutex> lock(_layerLogMutex);
        for (auto& m : _layerLog) out.push_back(std::move(m));
        _layerLog.clear();
        return out;
    }

private:
    static bool hasInstanceLayer(const char* name) {
        uint32_t count = 0;
        vkEnumerateInstanceLayerProperties(&count, nullptr);
        std::vector<VkLayerProperties> props(count);
        vkEnumerateInstanceLayerProperties(&count, props.data());
        return std::any_of(props.begin(), props.end(),
                           [&](const VkLayerProperties& p) { return std::strcmp(p.layerName, name) == 0; });
    }

    static bool hasInstanceExtension(const char* name) {
        uint32_t count = 0;
        vkEnumerateInstanceExtensionProperties(nullptr, &count, nullptr);
        std::vector<VkExtensionProperties> props(count);
        vkEnumerateInstanceExtensionProperties(nullptr, &count, props.data());
        return std::any_of(props.begin(), props.end(),
                           [&](const VkExtensionProperties& p) { return std::strcmp(p.extensionName, name) == 0; });
    }

    // The layer may report from driver threads, so messages land in a mutex-guarded side log.
    static VKAPI_ATTR VkBool32 VKAPI_CALL onValidationMessage(
            VkDebugUtilsMessageSeverityFlagBitsEXT severity, VkDebugUtilsMessageTypeFlagsEXT,
            const VkDebugUtilsMessengerCallbackDataEXT* data, void* userData) {
        auto* self = static_cast<VulkanDevice*>(userData);
        const char* tag = (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) ? "[VK Error] " : "[VK Warning] ";
        std::string msg = std::string(tag) + (data && data->pMessage ? data->pMessage : "");
        SDL_Log("%s", msg.c_str());
        std::lock_guard<std::mutex> lock(self->_layerLogMutex);
        if (self->_layerLog.size() < 64) self->_layerLog.push_back(std::move(msg));
        return VK_FALSE;
    }

    void createDebugMessenger() {
        auto createFn = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(
            vkGetInstanceProcAddr(_instance, "vkCreateDebugUtilsMessengerEXT"));
        if (!createFn) return;
        VkDebugUtilsMessengerCreateInfoEXT mci{VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
        mci.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
                              VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
        mci.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                          VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                          VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
        mci.pfnUserCallback = &VulkanDevice::onValidationMessage;
        mci.pUserData = this;
        if (createFn(_instance, &mci, nullptr, &_debugMessenger) != VK_SUCCESS) {
            _debugMessenger = VK_NULL_HANDLE;
        }
    }

    void recreateSwapchainFromWindow() {
        int w = 0, h = 0;
        SDL_GetWindowSizeInPixels(_window, &w, &h);
        if (w > 0 && h > 0) _swapchain->resize(static_cast<uint32_t>(w), static_cast<uint32_t>(h));
    }

    // Picks a GPU that supports Vulkan 1.3 dynamicRendering + synchronization2, VK_KHR_swapchain and
    // a graphics queue that can present to the window surface; discrete GPUs are preferred.
    void selectPhysicalDevice() {
        uint32_t gpuCount = 0;
        vkEnumeratePhysicalDevices(_instance, &gpuCount, nullptr);
        if (gpuCount == 0) throw std::runtime_error("No Vulkan-capable GPU found");
        std::vector<VkPhysicalDevice> gpus(gpuCount);
        vkEnumeratePhysicalDevices(_instance, &gpuCount, gpus.data());

        int bestScore = -1;
        std::string rejected;
        for (VkPhysicalDevice gpu : gpus) {
            VkPhysicalDeviceProperties props{};
            vkGetPhysicalDeviceProperties(gpu, &props);
            auto reject = [&](const char* why) {
                rejected += std::string("\n  ") + props.deviceName + ": " + why;
            };

            if (props.apiVersion < VK_API_VERSION_1_3) { reject("Vulkan 1.3 not supported"); continue; }

            VkPhysicalDeviceVulkan13Features f13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
            VkPhysicalDeviceFeatures2 f2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
            f2.pNext = &f13;
            vkGetPhysicalDeviceFeatures2(gpu, &f2);
            if (!f13.dynamicRendering || !f13.synchronization2) {
                reject("dynamicRendering/synchronization2 not supported");
                continue;
            }

            uint32_t extCount = 0;
            vkEnumerateDeviceExtensionProperties(gpu, nullptr, &extCount, nullptr);
            std::vector<VkExtensionProperties> extProps(extCount);
            vkEnumerateDeviceExtensionProperties(gpu, nullptr, &extCount, extProps.data());
            auto hasExt = [&](const char* name) {
                return std::any_of(extProps.begin(), extProps.end(),
                                   [&](const VkExtensionProperties& e) { return std::strcmp(e.extensionName, name) == 0; });
            };
            if (!hasExt(VK_KHR_SWAPCHAIN_EXTENSION_NAME)) { reject("VK_KHR_swapchain missing"); continue; }

            uint32_t qCount = 0;
            vkGetPhysicalDeviceQueueFamilyProperties(gpu, &qCount, nullptr);
            std::vector<VkQueueFamilyProperties> qProps(qCount);
            vkGetPhysicalDeviceQueueFamilyProperties(gpu, &qCount, qProps.data());
            uint32_t qFamily = UINT32_MAX;
            for (uint32_t i = 0; i < qCount; ++i) {
                VkBool32 present = VK_FALSE;
                vkGetPhysicalDeviceSurfaceSupportKHR(gpu, i, _surface, &present);
                if ((qProps[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) && present) { qFamily = i; break; }
            }
            if (qFamily == UINT32_MAX) { reject("no graphics queue can present to this window"); continue; }

            int score = (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) ? 2
                      : (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU) ? 1 : 0;
            if (score > bestScore) {
                bestScore = score;
                _phys = gpu;
                _physProps = props;
                _qFamily = qFamily;
                _hasPortabilitySubset = hasExt("VK_KHR_portability_subset");
            }
        }
        if (bestScore < 0) throw std::runtime_error("No suitable Vulkan GPU:" + rejected);
    }

    std::unique_ptr<VulkanBuffer> createHostBuffer(VkBufferUsageFlags usage, size_t size) {
        VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bci.size = size;
        bci.usage = usage;
        bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        VkBuffer buf = VK_NULL_HANDLE;
        vkCheck(vkCreateBuffer(_device, &bci, nullptr, &buf), "vkCreateBuffer");

        VkMemoryRequirements mr{};
        vkGetBufferMemoryRequirements(_device, buf, &mr);
        VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        mai.allocationSize = mr.size;
        mai.memoryTypeIndex = findMemoryType(_phys, mr.memoryTypeBits,
                                             VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        VkDeviceMemory mem = VK_NULL_HANDLE;
        vkCheck(vkAllocateMemory(_device, &mai, nullptr, &mem), "vkAllocateMemory(buffer)");
        vkCheck(vkBindBufferMemory(_device, buf, mem, 0), "vkBindBufferMemory");

        void* mapped = nullptr;
        vkCheck(vkMapMemory(_device, mem, 0, size, 0, &mapped), "vkMapMemory");
        return std::make_unique<VulkanBuffer>(_device, buf, mem, size, mapped);
    }

    VkShaderModule createShaderModule(const std::string& name) {
        auto bytes = readSpvFile(name);
        VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        ci.codeSize = bytes.size();
        ci.pCode = reinterpret_cast<const uint32_t*>(bytes.data());
        VkShaderModule m = VK_NULL_HANDLE;
        vkCheck(vkCreateShaderModule(_device, &ci, nullptr, &m), "vkCreateShaderModule");
        return m;
    }

    SDL_Window* _window;
    VkInstance _instance = VK_NULL_HANDLE;
    bool _validationActive = false;
    VkDebugUtilsMessengerEXT _debugMessenger = VK_NULL_HANDLE;
    std::mutex _layerLogMutex;
    std::vector<std::string> _layerLog;
    VkSurfaceKHR _surface = VK_NULL_HANDLE;
    VkPhysicalDevice _phys = VK_NULL_HANDLE;
    VkPhysicalDeviceProperties _physProps{};
    uint32_t _qFamily = 0;
    bool _hasPortabilitySubset = false;
    bool _supportsWireframe = false;
    VkDevice _device = VK_NULL_HANDLE;
    VkQueue _queue = VK_NULL_HANDLE;
    VkCommandPool _cmdPool = VK_NULL_HANDLE;
    VkQueryPool _timestampPool = VK_NULL_HANDLE;
    std::array<bool, kMaxFramesInFlight> _slotHasTimestamp{};
    double _lastGpuFrameMs = 0.0;
    std::array<VkCommandBuffer, kMaxFramesInFlight> _cmdBufs{};
    std::array<VkSemaphore, kMaxFramesInFlight> _imgAvailSems{};
    std::array<VkFence, kMaxFramesInFlight> _inFlightFences{};
    VkDescriptorSetLayout _dsLayout = VK_NULL_HANDLE;
    VkPipelineLayout _pipeLayout = VK_NULL_HANDLE;
    VkDescriptorPool _dsPool = VK_NULL_HANDLE;
    VkDescriptorPool _imguiPool = VK_NULL_HANDLE;
    std::array<VkDescriptorSet, kMaxFramesInFlight> _sceneSets{};
    std::array<VkDescriptorSet, kMaxFramesInFlight> _postSets{};
    std::array<std::unique_ptr<VulkanBuffer>, kMaxFramesInFlight> _uniformRings;
    std::array<VulkanBuffer*, kMaxFramesInFlight> _uniformRingPtrs{};
    VkSampler _linSampler = VK_NULL_HANDLE;
    VkSampler _nearSampler = VK_NULL_HANDLE;
    VkShaderModule _sceneVertMod = VK_NULL_HANDLE;
    VkShaderModule _sceneFragMod = VK_NULL_HANDLE;
    VkShaderModule _postVertMod = VK_NULL_HANDLE;
    VkShaderModule _postFragMod = VK_NULL_HANDLE;
    std::unique_ptr<VulkanSwapchain> _swapchain;
    std::unique_ptr<VulkanCommandList> _cmdList;
    int _maxInFlight = 3;
    uint32_t _frameSlot = 0;
    uint32_t _currentSwapImg = 0;
    std::vector<std::string> _barrierLog;
    std::vector<std::string> _validationLog;
};

} // namespace

std::unique_ptr<IDevice> createVulkanDevice(SDL_Window* window, const DeviceOptions& options) {
    return std::make_unique<VulkanDevice>(window, options);
}

} // namespace rhi
