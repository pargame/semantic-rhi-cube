#pragma once

#include <SDL3/SDL.h>
#include <imgui.h>
#include <imgui_impl_sdl3.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

#include "core/LabState.hpp"
#include "core/Math3D.hpp"
#include "core/SceneGeometry.hpp"
#include "rhi/Rhi.hpp"

class LabApp {
public:
    explicit LabApp(std::unique_ptr<rhi::IDevice> device)
        : _device(std::move(device)),
          _psoCache(_device.get()),
          _adapterInfo(_device->adapterInfo()),
          _lastFrameTime(std::chrono::steady_clock::now()) {
        _cubeVB = _device->createBuffer(rhi::BufferUsage::Vertex, kCubeVertices.data(), sizeof(kCubeVertices));
        _cubeIB = _device->createBuffer(rhi::BufferUsage::Index, kCubeIndices.data(), sizeof(kCubeIndices));
        _quadVB = _device->createBuffer(rhi::BufferUsage::Vertex, kQuadVertices.data(), sizeof(kQuadVertices));
        _quadIB = _device->createBuffer(rhi::BufferUsage::Index, kQuadIndices.data(), sizeof(kQuadIndices));

        recreateSceneTargets(desiredTargetConfig());
    }

    ~LabApp() {
        _device->waitIdle();
    }

    bool handleEvent(const SDL_Event& ev) {
        ImGui_ImplSDL3_ProcessEvent(&ev);
        if (ev.type == SDL_EVENT_QUIT) return false;
        if (ev.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED) {
            uint32_t w = static_cast<uint32_t>(ev.window.data1);
            uint32_t h = static_cast<uint32_t>(ev.window.data2);
            if (w > 0 && h > 0) {
                // Scene targets follow in tickAndRender(), which also catches backend-internal resizes.
                _device->waitIdle();
                _device->swapchain()->resize(w, h);
            }
        }
        ImGuiIO& io = ImGui::GetIO();
        if (!io.WantCaptureMouse) {
            if (ev.type == SDL_EVENT_MOUSE_BUTTON_DOWN && ev.button.button == SDL_BUTTON_LEFT) {
                _dragging = true;
            } else if (ev.type == SDL_EVENT_MOUSE_BUTTON_UP && ev.button.button == SDL_BUTTON_LEFT) {
                _dragging = false;
            } else if (ev.type == SDL_EVENT_MOUSE_MOTION && _dragging) {
                _settings.cameraYaw -= ev.motion.xrel * 0.008f;
                _settings.cameraPitch = std::clamp(_settings.cameraPitch + ev.motion.yrel * 0.008f, -1.4f, 1.4f);
            } else if (ev.type == SDL_EVENT_MOUSE_WHEEL) {
                _settings.cameraDistance = std::clamp(_settings.cameraDistance - ev.wheel.y * 0.35f, 2.0f, 10.0f);
            }
        }
        return true;
    }

    void tickAndRender() {
        _device->runFrame([this] { renderFrame(); });
    }

private:
    // Everything that determines the Scene Pass render targets; any change forces re-allocation.
    struct SceneTargetConfig {
        int               sampleCount = 0;
        int               pixelScale = 0;
        rhi::TextureFormat format = rhi::TextureFormat::RGBA16F;
        uint32_t          swapW = 0;
        uint32_t          swapH = 0;

        bool operator==(const SceneTargetConfig&) const = default;
    };

    SceneTargetConfig desiredTargetConfig() const {
        // Gamma-space blending is a glass-only experiment; while the glass is hidden its (hidden) toggle
        // must not change the scene format.
        const bool gammaSpace = _settings.showGlass && _settings.gammaSpaceBlend;
        return {
            _settings.sampleCount,
            _settings.pixelScale,
            gammaSpace ? rhi::TextureFormat::RGBA8_UNORM : rhi::TextureFormat::RGBA16F,
            _device->swapchain()->width(),
            _device->swapchain()->height(),
        };
    }

    void renderFrame() {
        auto now = std::chrono::steady_clock::now();
        double dt = std::chrono::duration<double>(now - _lastFrameTime).count();
        _lastFrameTime = now;
        if (dt > 0.0) {
            _fpsAccumSec += dt;
            ++_fpsAccumFrames;
            if (_fpsAccumSec >= 0.25 || _telemetry.fps == 0.0) {
                _telemetry.fps = static_cast<double>(_fpsAccumFrames) / _fpsAccumSec;
                _telemetry.cpuFrameMs = (_fpsAccumSec / static_cast<double>(_fpsAccumFrames)) * 1000.0;
                _fpsAccumSec = 0.0;
                _fpsAccumFrames = 0;
            }
        }
        if (!_settings.paused) {
            // Clamp so a long stall (e.g. resuming from minimize) does not jump the rotation.
            _angle += 0.85 * static_cast<double>(_settings.rotationSpeed) * std::min(dt, 0.1);
        }

        // Sync Stage 9 runtime settings
        if (_device->maxInFlight() != _settings.maxInFlight) {
            _device->setMaxInFlight(_settings.maxInFlight);
        }
        if (_device->swapchain()->vsync() != _settings.vsync) {
            _device->waitIdle();
            _device->swapchain()->setVSync(_settings.vsync);
        }

        // Re-sync Scene Pass targets (MSAA, pixelScale, linear/gamma format, swapchain size)
        const SceneTargetConfig desired = desiredTargetConfig();
        if (desired != _target) {
            if (desired.swapW != _target.swapW || desired.swapH != _target.swapH) {
                ++_telemetry.renegotiationCount;
            }
            _device->waitIdle();
            recreateSceneTargets(desired);
        }

        // Resolve every PSO before beginFrame(): a compile failure then throws while no frame slot is held.
        const bool useMsaa = (_target.sampleCount > 1);
        const bool useGammaSpace = (_target.format == rhi::TextureFormat::RGBA8_UNORM);
        const bool drawGlass = _settings.showGlass;

        rhi::PipelineDesc cubePsoDesc{};
        cubePsoDesc.passKind = rhi::ShaderPassKind::Scene;
        cubePsoDesc.colorFormat = _target.format;
        cubePsoDesc.depthFormat = rhi::TextureFormat::Depth32F;
        cubePsoDesc.hasDepth = true;
        cubePsoDesc.sampleCount = static_cast<uint32_t>(_target.sampleCount);
        cubePsoDesc.cullMode = static_cast<rhi::CullMode>(_settings.cullMode);
        cubePsoDesc.fillMode = (_settings.wireframe && _adapterInfo.supportsWireframe)
            ? rhi::FillMode::Wireframe : rhi::FillMode::Solid;
        cubePsoDesc.depthTest = _settings.depthTest;
        cubePsoDesc.depthWrite = _settings.depthTest;
        cubePsoDesc.blendEnable = false;
        auto* cubePso = getPipeline(cubePsoDesc);

        rhi::IPipelineState* glassPso = nullptr;
        if (drawGlass) {
            rhi::PipelineDesc glassPsoDesc = cubePsoDesc;
            glassPsoDesc.cullMode = rhi::CullMode::None;
            glassPsoDesc.depthWrite = false;
            glassPsoDesc.blendEnable = true;
            glassPso = getPipeline(glassPsoDesc);
        }

        rhi::PipelineDesc postPsoDesc{};
        postPsoDesc.passKind = rhi::ShaderPassKind::PostProcess;
        postPsoDesc.colorFormat = _device->swapchain()->format();
        postPsoDesc.hasDepth = false;
        postPsoDesc.sampleCount = 1;
        postPsoDesc.cullMode = rhi::CullMode::None;
        postPsoDesc.depthTest = false;
        postPsoDesc.depthWrite = false;
        postPsoDesc.blendEnable = false;
        auto* postPso = getPipeline(postPsoDesc);

        auto* cmd = _device->beginFrame();
        if (!cmd) return;

        _device->beginImGuiFrame();
        buildImGuiPanel();
        ImGui::Render();

        const uint32_t sw = _device->swapchain()->width();
        const uint32_t sh = _device->swapchain()->height();
        const uint32_t rw = _sceneResolveTex->desc().width;
        const uint32_t rh = _sceneResolveTex->desc().height;

        // Compute camera & matrices (Stage 2 & 3)
        float aspect = (sh > 0) ? static_cast<float>(sw) / static_cast<float>(sh) : 1.0f;
        Vec3 camPos{
            _settings.cameraDistance * std::cos(_settings.cameraPitch) * std::sin(_settings.cameraYaw),
            _settings.cameraDistance * std::sin(_settings.cameraPitch),
            _settings.cameraDistance * std::cos(_settings.cameraPitch) * std::cos(_settings.cameraYaw)
        };
        Matrix4x4 view = Matrix4x4::lookAt(camPos, {0, 0, 0}, {0, 1, 0});
        Matrix4x4 proj = (_settings.projection == ProjectionMode::Perspective)
            ? Matrix4x4::perspective(_settings.fovDeg * 3.14159265f / 180.0f, aspect, 0.1f, 50.0f)
            : Matrix4x4::orthographic(1.9f, aspect, 0.1f, 50.0f);

        Vec3 lightDir{
            std::cos(_settings.lightElevation) * std::sin(_settings.lightAzimuth),
            std::sin(_settings.lightElevation),
            std::cos(_settings.lightElevation) * std::cos(_settings.lightAzimuth)
        };
        lightDir = lightDir.normalized();

        cmd->begin();

        // ================= PASS 1: Scene Pass =================
        rhi::ITexture* colorAttachment = useMsaa ? _sceneMsaaTex.get() : _sceneResolveTex.get();
        rhi::ITexture* resolveAttachment = useMsaa ? _sceneResolveTex.get() : nullptr;

        cmd->barrier(colorAttachment,
                     useMsaa ? rhi::ResourceState::RenderTarget : rhi::ResourceState::ShaderRead,
                     rhi::ResourceState::RenderTarget, "SceneColor");
        cmd->barrier(_sceneDepthTex.get(), rhi::ResourceState::DepthWrite, rhi::ResourceState::DepthWrite, "SceneDepth");

        rhi::RenderPassDesc pass1{};
        pass1.colorTarget = colorAttachment;
        pass1.resolveTarget = resolveAttachment;
        pass1.depthTarget = _sceneDepthTex.get();
        pass1.clearColor = true;
        pass1.clearValue = {0.03f, 0.045f, 0.08f, 1.0f};
        pass1.clearDepth = true;
        pass1.width = rw;
        pass1.height = rh;

        cmd->beginRenderPass(pass1);
        cmd->setViewport(0, 0, static_cast<float>(rw), static_cast<float>(rh));
        cmd->setScissor(0, 0, rw, rh);

        // 1A. Opaque Rotating Cube
        cmd->setPipeline(cubePso);

        SceneUniforms cubeU{};
        cubeU.modelMatrix = Matrix4x4::multiply(
            Matrix4x4::rotationY(static_cast<float>(_angle * 1.1)),
            Matrix4x4::rotationX(static_cast<float>(_angle * 0.7)));
        cubeU.viewMatrix = view;
        cubeU.projectionMatrix = proj;
        cubeU.lightDirIntensity = {lightDir.x, lightDir.y, lightDir.z, _settings.lightIntensity};
        cubeU.cameraPosMode = {camPos.x, camPos.y, camPos.z, static_cast<float>(_settings.shading)};
        cubeU.materialParams = {_settings.roughness, _settings.metallic, 1.0f, useGammaSpace ? 1.0f : 0.0f};
        cubeU.colorOverride = {0, 0, 0, 0};

        cmd->setVertexBuffer(_cubeVB.get());
        cmd->setIndexBuffer(_cubeIB.get());
        cmd->setUniform(&cubeU, sizeof(cubeU));
        cmd->drawIndexed(static_cast<uint32_t>(kCubeIndices.size()));

        // 1B. Translucent Glass Panes (Stage 6 Transparency & Blending)
        if (drawGlass) {
            cmd->setPipeline(glassPso);
            cmd->setVertexBuffer(_quadVB.get());
            cmd->setIndexBuffer(_quadIB.get());

            struct GlassPane { Vec3 pos; std::array<float, 3> tint; float alpha; };
            std::vector<GlassPane> panes = {
                { {0.0f, 0.0f,  1.35f}, {0.10f, 0.72f, 1.00f}, 0.45f }, // Cyan front pane
                { {0.0f, 0.0f, -1.35f}, {1.00f, 0.55f, 0.12f}, 0.55f }  // Amber back pane
            };

            auto distSq = [&](const GlassPane& p) {
                Vec3 d = p.pos - camPos;
                return Vec3::dot(d, d);
            };
            if (_settings.sortGlass) {
                std::sort(panes.begin(), panes.end(), [&](const GlassPane& a, const GlassPane& b) {
                    return distSq(a) > distSq(b); // Back-to-Front
                });
            } else {
                std::sort(panes.begin(), panes.end(), [&](const GlassPane& a, const GlassPane& b) {
                    return distSq(a) < distSq(b); // Deliberately wrong Front-to-Back
                });
            }

            for (const auto& pane : panes) {
                SceneUniforms gu = cubeU;
                gu.modelMatrix = Matrix4x4::translation(pane.pos.x, pane.pos.y, pane.pos.z);
                gu.materialParams[2] = pane.alpha;
                gu.colorOverride = {pane.tint[0], pane.tint[1], pane.tint[2], 1.0f};
                cmd->setUniform(&gu, sizeof(gu));
                cmd->drawIndexed(static_cast<uint32_t>(kQuadIndices.size()));
            }
        }

        cmd->endRenderPass();

        // ================= PASS 2: PostProcess + ImGui =================
        cmd->barrier(_sceneResolveTex.get(), rhi::ResourceState::RenderTarget, rhi::ResourceState::ShaderRead, "SceneResolve");
        cmd->barrier(nullptr, rhi::ResourceState::Present, rhi::ResourceState::RenderTarget, "SwapchainBackbuffer");

        rhi::RenderPassDesc pass2{};
        pass2.colorTarget = nullptr; // swapchain
        pass2.clearColor = true;
        pass2.clearValue = {0, 0, 0, 1};
        pass2.width = sw;
        pass2.height = sh;

        cmd->beginRenderPass(pass2);
        cmd->setViewport(0, 0, static_cast<float>(sw), static_cast<float>(sh));
        cmd->setScissor(0, 0, sw, sh);

        cmd->setPipeline(postPso);

        PostUniforms postU{};
        postU.exposure = _settings.exposure;
        postU.toneMapMode = static_cast<int>(_settings.toneMap);
        postU.srgbEncode = _settings.srgbEncode ? 1 : 0;
        postU.quantizeBits = _settings.quantizeBits;
        postU.decodeGammaInput = useGammaSpace ? 1 : 0;

        cmd->setTexture(_sceneResolveTex.get(),
                        (_target.pixelScale > 1) ? rhi::SamplerKind::NearestClamp : rhi::SamplerKind::LinearClamp);
        cmd->setUniform(&postU, sizeof(postU));
        cmd->drawFullscreenTriangle();

        cmd->renderImGui();
        cmd->endRenderPass();

        cmd->barrier(nullptr, rhi::ResourceState::RenderTarget, rhi::ResourceState::Present, "SwapchainBackbuffer");
        cmd->end();

        _device->endFrameAndPresent();

        _telemetry.gpuFrameMs = _device->lastGpuFrameMs();
        _telemetry.barrierLog = _device->consumeBarrierLog();
        auto valMsgs = _device->consumeValidationLog();
        for (auto& m : valMsgs) {
            if (_telemetry.validationLog.size() > 30) _telemetry.validationLog.erase(_telemetry.validationLog.begin());
            _telemetry.validationLog.push_back(std::move(m));
        }
    }

    rhi::IPipelineState* getPipeline(const rhi::PipelineDesc& desc) {
        return _psoCache.getOrCreate(desc, _telemetry.psoHits, _telemetry.psoMisses, _telemetry.lastPsoCompileMs);
    }

    void recreateSceneTargets(const SceneTargetConfig& cfg) {
        const uint32_t sw = std::max(1u, cfg.swapW);
        const uint32_t sh = std::max(1u, cfg.swapH);
        const uint32_t scale = static_cast<uint32_t>(std::max(1, cfg.pixelScale));
        const uint32_t rw = std::max(1u, sw / scale);
        const uint32_t rh = std::max(1u, sh / scale);

        _target = cfg;
        _telemetry.currentWidth = sw;
        _telemetry.currentHeight = sh;

        rhi::TextureDesc resolveDesc{};
        resolveDesc.width = rw;
        resolveDesc.height = rh;
        resolveDesc.format = cfg.format;
        resolveDesc.sampleCount = 1;
        resolveDesc.renderTarget = true;
        resolveDesc.shaderRead = true;
        resolveDesc.debugName = "SceneResolve";
        _sceneResolveTex = _device->createTexture(resolveDesc);

        if (cfg.sampleCount > 1) {
            rhi::TextureDesc msaaDesc = resolveDesc;
            msaaDesc.sampleCount = static_cast<uint32_t>(cfg.sampleCount);
            msaaDesc.shaderRead = false;
            msaaDesc.memoryless = true;
            msaaDesc.debugName = "SceneMSAA";
            _sceneMsaaTex = _device->createTexture(msaaDesc);
        } else {
            _sceneMsaaTex.reset();
        }

        rhi::TextureDesc depthDesc{};
        depthDesc.width = rw;
        depthDesc.height = rh;
        depthDesc.format = rhi::TextureFormat::Depth32F;
        depthDesc.sampleCount = static_cast<uint32_t>(cfg.sampleCount);
        depthDesc.renderTarget = true;
        depthDesc.shaderRead = false;
        depthDesc.memoryless = true;
        depthDesc.debugName = "SceneDepth";
        _sceneDepthTex = _device->createTexture(depthDesc);
    }

    template <size_t N>
    static bool optionCombo(const char* label, int& value, const std::array<IntOption, N>& options) {
        const IntOption* current = &options[0];
        for (const auto& o : options) {
            if (o.value == value) current = &o;
        }
        bool changed = false;
        if (ImGui::BeginCombo(label, current->label)) {
            for (const auto& o : options) {
                const bool selected = (&o == current);
                if (ImGui::Selectable(o.label, selected)) {
                    value = o.value;
                    changed = true;
                }
                if (selected) ImGui::SetItemDefaultFocus();
            }
            ImGui::EndCombo();
        }
        return changed;
    }

    void buildImGuiPanel() {
        ImGui::SetNextWindowPos(ImVec2(14, 14), ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowSize(ImVec2(410, 740), ImGuiCond_FirstUseEver);
        ImGui::Begin("Semantic 3D Lab (0-9 Stages)");
        const float availW = ImGui::GetContentRegionAvail().x;
        ImGui::PushItemWidth(std::max(120.0f, std::min(availW * 0.65f, availW - 155.0f)));

        // Quick Presets
        if (ImGui::CollapsingHeader("Quick Presets", ImGuiTreeNodeFlags_DefaultOpen)) {
            const ImGuiStyle& style = ImGui::GetStyle();
            const float rightEdge = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
            for (size_t i = 0; i < kLabPresets.size(); ++i) {
                const LabPreset& preset = kLabPresets[i];
                if (i > 0) {
                    // Flow layout: stay on the current row while the next button still fits.
                    const float buttonW = ImGui::CalcTextSize(preset.label).x + style.FramePadding.x * 2.0f;
                    if (ImGui::GetItemRectMax().x + style.ItemSpacing.x + buttonW <= rightEdge) ImGui::SameLine();
                }
                if (ImGui::Button(preset.label)) _settings.applyPreset(preset);
            }
            ImGui::TextDisabled("Default resets all; others keep camera & pacing.");
        }

        // Stage 0 Live Monitor
        if (ImGui::CollapsingHeader("Stage 0: Bootstrap & Contracts (Live)", ImGuiTreeNodeFlags_DefaultOpen)) {
            ImGui::Text("Backend: %s", _adapterInfo.backendName.c_str());
            ImGui::Text("GPU: %s", _adapterInfo.deviceName.c_str());
            ImGui::Text("Memory: %s", _adapterInfo.memoryTopology.c_str());
            ImGui::Text("Barriers: %s", _adapterInfo.barrierModel.c_str());
            ImGui::Separator();
            ImGui::Text("PSO Cache: %zu entries | Hit: %llu | Miss: %llu",
                        _psoCache.size(),
                        static_cast<unsigned long long>(_telemetry.psoHits),
                        static_cast<unsigned long long>(_telemetry.psoMisses));
            ImGui::Text("Last PSO Compile: %.3f ms", _telemetry.lastPsoCompileMs);
            ImGui::Text("Resize Renegotiations: %u (%ux%u)",
                        _telemetry.renegotiationCount, _telemetry.currentWidth, _telemetry.currentHeight);

            if (ImGui::TreeNode("Frame Barrier Log")) {
                for (const auto& b : _telemetry.barrierLog) {
                    ImGui::BulletText("%s", b.c_str());
                }
                ImGui::TreePop();
            }
            if (_adapterInfo.supportsValidationPanel && ImGui::TreeNode("Validation Messages")) {
                if (!_adapterInfo.validationLayerActive) {
                    ImGui::TextDisabled("Validation layer off: barrier self-checks only (Debug build or --validate).");
                }
                if (_telemetry.validationLog.empty()) ImGui::TextDisabled("No validation warnings.");
                for (const auto& v : _telemetry.validationLog) ImGui::TextWrapped("%s", v.c_str());
                ImGui::TreePop();
            }
        }

        // Stage 2 & 3
        if (ImGui::CollapsingHeader("Stage 2-3: Time & Observer")) {
            ImGui::Checkbox("Pause Rotation", &_settings.paused);
            ImGui::SliderFloat("Rotation Speed", &_settings.rotationSpeed, 0.0f, 3.0f);
            ImGui::SliderFloat("FOV (deg)", &_settings.fovDeg, 30.0f, 100.0f);
            ImGui::TextDisabled("Drag viewport to orbit, scroll to zoom.");
        }

        // Stage 4
        if (ImGui::CollapsingHeader("Stage 4: Culling & Projection", ImGuiTreeNodeFlags_DefaultOpen)) {
            int proj = static_cast<int>(_settings.projection);
            if (ImGui::Combo("Projection", &proj, "Perspective\0Orthographic\0")) {
                _settings.projection = static_cast<ProjectionMode>(proj);
            }
            ImGui::Combo("Cull Mode (PSO)", &_settings.cullMode, "None\0Back\0Front\0");
            if (_adapterInfo.supportsWireframe) {
                ImGui::Checkbox("Wireframe (PSO)", &_settings.wireframe);
            } else {
                ImGui::BeginDisabled();
                bool off = false;
                ImGui::Checkbox("Wireframe (PSO)", &off);
                ImGui::EndDisabled();
                ImGui::SameLine();
                ImGui::TextDisabled("(fillModeNonSolid unsupported)");
            }
        }

        // Stage 5
        if (ImGui::CollapsingHeader("Stage 5: Discretization & MSAA", ImGuiTreeNodeFlags_DefaultOpen)) {
            optionCombo("MSAA (PSO)", _settings.sampleCount, kMsaaOptions);
            ImGui::SliderInt("Pixel Zoom (1-8x)", &_settings.pixelScale, 1, 8);
        }

        // Stage 6
        if (ImGui::CollapsingHeader("Stage 6: Occlusion & Transparency", ImGuiTreeNodeFlags_DefaultOpen)) {
            ImGui::Checkbox("Depth Test / Z-Test (PSO)", &_settings.depthTest);
            ImGui::Checkbox("Show Translucent Glass (2 Panes)", &_settings.showGlass);
            if (_settings.showGlass) {
                ImGui::Checkbox("Depth-Sort Glass (Back-to-Front)", &_settings.sortGlass);
                ImGui::Checkbox("Gamma-Space Blending (RGBA8_UNORM)", &_settings.gammaSpaceBlend);
                if (_settings.gammaSpaceBlend) {
                    ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.25f, 1.0f), "Note: >1.0 HDR clipped in RGBA8 mode.");
                }
            }
        }

        // Stage 7
        if (ImGui::CollapsingHeader("Stage 7: Optical Shading (PBR)", ImGuiTreeNodeFlags_DefaultOpen)) {
            int sh = static_cast<int>(_settings.shading);
            if (ImGui::Combo("Shading Model", &sh, "Silhouette\0Lambert\0Cook-Torrance PBR\0")) {
                _settings.shading = static_cast<ShadingMode>(sh);
            }
            if (_settings.shading == ShadingMode::PBR) {
                ImGui::SliderFloat("Roughness", &_settings.roughness, 0.04f, 1.0f);
                ImGui::SliderFloat("Metallic", &_settings.metallic, 0.0f, 1.0f);
            }
            ImGui::SliderFloat("Light Azimuth", &_settings.lightAzimuth, -3.14f, 3.14f);
            ImGui::SliderFloat("Light Elevation", &_settings.lightElevation, -1.2f, 1.4f);
        }

        // Stage 8
        if (ImGui::CollapsingHeader("Stage 8: HDR, Tone Map & Quantize", ImGuiTreeNodeFlags_DefaultOpen)) {
            ImGui::SliderFloat("Light Intensity (HDR)", &_settings.lightIntensity, 0.2f, 8.0f);
            ImGui::SliderFloat("Exposure", &_settings.exposure, 0.2f, 4.0f);
            int tm = static_cast<int>(_settings.toneMap);
            if (ImGui::Combo("Tone Mapping", &tm, "Clamp (LDR)\0Reinhard\0ACES Filmic\0")) {
                _settings.toneMap = static_cast<ToneMapMode>(tm);
            }
            ImGui::Checkbox("sRGB Gamma Encoding", &_settings.srgbEncode);
            optionCombo("Bit Quantization", _settings.quantizeBits, kQuantizeOptions);
        }

        // Stage 9
        if (ImGui::CollapsingHeader("Stage 9: Temporal Isolation & VSync", ImGuiTreeNodeFlags_DefaultOpen)) {
            ImGui::SliderInt("In-Flight Frame Slots", &_settings.maxInFlight, 1, 3);
            ImGui::Checkbox("VSync (Display Sync)", &_settings.vsync);
            ImGui::Text("FPS: %6.1f | CPU: %5.2f ms | GPU: %5.2f ms",
                        _telemetry.fps, _telemetry.cpuFrameMs, _telemetry.gpuFrameMs);
        }

        ImGui::PopItemWidth();
        ImGui::End();
    }

    std::unique_ptr<rhi::IDevice> _device;
    rhi::PipelineCache _psoCache;
    rhi::AdapterInfo _adapterInfo;

    std::unique_ptr<rhi::IBuffer> _cubeVB;
    std::unique_ptr<rhi::IBuffer> _cubeIB;
    std::unique_ptr<rhi::IBuffer> _quadVB;
    std::unique_ptr<rhi::IBuffer> _quadIB;

    std::unique_ptr<rhi::ITexture> _sceneMsaaTex;
    std::unique_ptr<rhi::ITexture> _sceneResolveTex;
    std::unique_ptr<rhi::ITexture> _sceneDepthTex;

    SceneTargetConfig _target{}; // configuration the live scene targets were created with

    LabSettings _settings{};
    TelemetryState _telemetry{};
    double _angle = 0.0;
    bool _dragging = false;
    std::chrono::steady_clock::time_point _lastFrameTime;
    double _fpsAccumSec = 0.0;
    uint32_t _fpsAccumFrames = 0;
};
