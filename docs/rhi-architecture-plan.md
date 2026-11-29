# Semantic RHI Cube — 아키텍처 설계 문서

> **상위 설계 기준**: [`rotating-cube-3d/docs/3d-rendering-semantics.md`](https://github.com/pargame/rotating-cube-3d/blob/main/docs/3d-rendering-semantics.md)
>
> 본 문서는 3D 렌더링의 의미론적 0–9단계를 **Thin RHI(Render Hardware Interface)**로 추상화해 **Metal · Vulkan · Direct3D 12** 위에서 단일 2-Pass 렌더러와 **실시간 인터랙티브 학습 UI(Dear ImGui)**로 검증하는 `semantic-rhi-cube`의 아키텍처 설계서입니다.

---

## 1. 프로젝트 역할 분담과 설계 원칙

| 프로젝트 | 정체성 | 외부 의존성 | 역할 |
| :--- | :--- | :--- | :--- |
| **`rotating-cube-3d`** | Raw 3백엔드 비교 기준선 | 없음 | 각 그래픽스 API가 0–9단계 계약을 날것으로 구현하는 방식 비교 |
| **`semantic-rhi-cube`** | Thin RHI + 인터랙티브 랩 | `SDL3`, `Dear ImGui` | 상위 2-Pass 렌더러와 UI를 1번만 작성해 3개 백엔드에서 공통 실행 |

### 핵심 설계 원칙
1. **의미론 1:1 매핑**: RHI 인터페이스와 상태 구조체가 `3d-rendering-semantics.md`의 0–9단계 계약을 그대로 반영합니다.
2. **투명한 저수준 노출**: 불변 PSO 교체, 명시적 배리어, In-flight 프레임 격리, VSync 제어를 숨기지 않고 UI 컨트롤과 라이브 계측 패널로 드러냅니다.
3. **미니 엔진화 방지**: 학습·검증 목적에 불필요한 엔진 추상화(렌더 그래프, 범용 바인딩 등)는 의도적으로 배제합니다.

---

## 2. 전체 아키텍처와 2-Pass 렌더 흐름

### 2.1. 계층 구조

```mermaid
flowchart LR
    App["LabApp (2-Pass 렌더러 + Dear ImGui)"]
    Core["include/core (Math3D · SceneGeometry · LabState)"]
    RHI["include/rhi (Thin Semantic RHI + PipelineCache)"]
    SDL["SDL3 (창 · 입력 · 이벤트)"]

    Metal["MetalRhi (macOS)"]
    Vulkan["VulkanRhi (Windows · Linux · macOS)"]
    DX12["Dx12Rhi (Windows)"]

    App --> Core
    App --> RHI
    App --> SDL
    RHI --> Metal
    RHI --> Vulkan
    RHI --> DX12
```

### 2.2. 고정 2-Pass 렌더 경로와 배리어 흐름

패스당 바인딩은 **Uniform 1개 + Texture/Sampler 1세트**로 고정합니다.

```mermaid
flowchart LR
    P1["Pass 1: Scene Pass (Cube + Glass 2장)"]
    RT["Scene Target (RGBA16F 또는 RGBA8_UNORM)"]
    RES["MSAA Resolve (1x 또는 4x)"]
    BAR["Barrier: RenderTarget -> ShaderRead"]
    P2["Pass 2: PostProcess (노출 · 톤매핑 · 감마 · 양자화)"]
    UI["Dear ImGui 오버레이"]
    SW["Swapchain (BGRA8_UNORM) -> Present"]

    P1 --> RT --> RES --> BAR --> P2 --> UI --> SW
```

- **Pass 1 (Scene Pass)**: 기본 `RGBA16F` HDR 오프스크린 타겟과 `Depth32F`에 회전 큐브와 반투명 유리판 2장을 그립니다. `showGlass && gammaSpaceBlend`가 켜지면 타겟을 `RGBA8_UNORM`으로 재생성해 감마 공간 하드웨어 블렌딩과 HDR 클리핑을 직접 비교합니다.
- **Pass 2 (PostProcess + ImGui)**: Pass 1 리졸브 결과를 풀스크린 삼각형으로 샘플링해 노출 → 톤매핑(`Clamp` / `Reinhard` / `ACES`) → sRGB 감마 인코딩 → 비트 양자화(`8/4/2-bit`)를 적용한 뒤, 동일 렌더패스 안에서 ImGui 오버레이를 그려 스왑체인에 출력합니다.

---

## 3. Thin RHI 인터페이스와 핵심 설계 결정

### 3.1. 핵심 인터페이스 (`include/rhi/Rhi.hpp`)

| 타입 | 책임 | 주요 메서드 |
| :--- | :--- | :--- |
| **`IBuffer`** | 정점·인덱스·유니폼 버퍼 핸들 | `size()` |
| **`ITexture`** | 오프스크린 컬러·MSAA·깊이 텍스처 핸들 | `desc()` |
| **`IPipelineState`** | 불변 PSO 핸들 | `desc()` |
| **`ICommandList`** | 프레임 명령 기록 및 상태 전이 | `begin()`, `end()`, `barrier()`, `beginRenderPass()`, `endRenderPass()`, `setViewport()`, `setScissor()`, `setPipeline()`, `setVertexBuffer()`, `setIndexBuffer()`, `setUniform()`, `setTexture()`, `drawIndexed()`, `drawFullscreenTriangle()`, `renderImGui()`, `native()` |
| **`ISwapchain`** | 창 표면 결합·해상도·VSync 관리 | `width()`, `height()`, `format()`, `vsync()`, `setVSync()`, `resize()` |
| **`IDevice`** | GPU 탐색·자원 생성·프레임 수명·계측 | `adapterInfo()`, `swapchain()`, `createBuffer()`, `createTexture()`, `createPipeline()`, `setMaxInFlight()`, `maxInFlight()`, `waitIdle()`, `runFrame()`, `beginFrame()`, `endFrameAndPresent()`, `beginImGuiFrame()`, `lastGpuFrameMs()`, `consumeBarrierLog()`, `consumeValidationLog()` |
| **`PipelineCache`** | 불변 `PipelineDesc` 키 기반 PSO 캐시 | `getOrCreate()`, `size()` |

### 3.2. 프레임 생명주기

모든 PSO 조회(`getOrCreate`)는 `beginFrame()` 이전에 끝내, 컴파일 예외가 발생해도 프레임 슬롯이 잠기지 않게 보장합니다.

```mermaid
sequenceDiagram
    participant App as LabApp
    participant Dev as IDevice
    participant Cmd as ICommandList

    App->>Dev: runFrame()
    App->>App: 타겟 재생성(SceneTargetConfig) & PSO getOrCreate()
    App->>Dev: beginFrame()
    Dev-->>App: ICommandList*
    App->>Dev: beginImGuiFrame()
    App->>App: ImGui UI 빌드 & Render
    App->>Cmd: begin() -> Pass 1 -> Barrier -> Pass 2 + ImGui -> end()
    App->>Dev: endFrameAndPresent()
    App->>Dev: lastGpuFrameMs() / consumeBarrierLog() / consumeValidationLog()
```

### 3.3. 핵심 설계 결정

- **스왑체인 포맷 (`BGRA8_UNORM` 통일)**: `sRGB 감마 Off` 토글에서 하드웨어 `_SRGB` 강제 인코딩을 피하고, DX12 flip-model 제약과 Dear ImGui UNORM 전제를 동시에 충족합니다. Vulkan은 `BGRA8_UNORM` 미지원 시 `RGBA8_UNORM`으로 폴백합니다.
- **깊이 포맷 (`Depth32F` 단일 통일)**: Apple GPU 미지원 및 스텐실 미사용으로 `D24S8`을 제외했습니다. macOS(M4 TBDR)에서는 MSAA 컬러·깊이 타겟에 `memoryless` 스토리지를 사용해 타일 메모리 외부 트래픽을 줄입니다.
- **좌표계 및 Y축 규약**: 오른손 좌표계와 NDC `z ∈ [0, 1]`을 사용합니다. Vulkan의 Y축 반전은 음수 Viewport 높이(`height = -H`)로 통일해 3개 백엔드의 UV 방향을 일치시킵니다.
- **In-flight 슬롯 분리**: 프레임 슬롯은 최대 3개 고정 배열로 관리하며, 슬롯 수 변경 시 `waitIdle()`로 GPU를 비운 뒤 전환합니다. Vulkan의 present 대기 세마포어는 프레임 슬롯이 아닌 스왑체인 이미지별로 할당합니다.
- **5-State 텍스처 전용 배리어 Enum**:

```cpp
enum class ResourceState {
    RenderTarget,
    DepthWrite,
    ShaderRead,
    Present,
    CopyDst
};
```

<details>
<summary>5-State 배리어 Enum을 유지하기 위한 3가지 경계 규칙</summary>

1. **최초 `Undefined` 상태 내부 추적**: Vulkan 스왑체인 및 신규 텍스처의 초기 `UNDEFINED` 전이는 백엔드가 내부 상태로 추적합니다.
2. **MSAA 리졸브 전이 내부화**: `beginRenderPass()`에 `resolveTarget`이 전달될 때 DX12의 `RESOLVE_SOURCE` / `RESOLVE_DEST` 전이는 백엔드 내부에서 처리합니다.
3. **버퍼 초기화 1회 업로드**: 정점·인덱스 버퍼는 `createBuffer(usage, initialData, size)` 시점에 1회 업로드하며, 별도 런타임 버퍼 배리어를 노출하지 않습니다.

</details>

---

## 4. 0–9단계 의미론 매핑

> **계측 안내**: Apple Silicon(M4)은 통합 메모리 구조이므로 메모리 토폴로지나 배리어 차이가 화면 깨짐으로 즉시 드러나지 않을 수 있습니다. 0단계 항목은 GPU 타임스탬프(ms), PSO 컴파일 시간(ms), 배리어 로그, RHI 자체 Validation 로그로 확인합니다.

| 단계 | RHI 핵심 상태 / API | UI 컨트롤 | 체감 포인트 |
| :--- | :--- | :--- | :--- |
| **0단계 (GPU 탐색)** | `IDevice::adapterInfo()` | 라이브 어댑터 패널 | 백엔드·GPU·메모리 토폴로지 확인 |
| **0단계 (표면 재협상)** | `ISwapchain::resize()`, `SceneTargetConfig` | 리사이즈 카운터 | 창 크기·포맷 변경 시 타겟 재생성 추적 |
| **0단계 (메모리 토폴로지)** | `IDevice::createBuffer()` | 어댑터 메모리 표기 | 통합 메모리(M4) vs 호스트/업로드 힙 대조 |
| **0단계 (불변 PSO)** | `PipelineCache::getOrCreate()` | Hit/Miss & 컴파일 ms | 최초 Miss 컴파일 비용 vs 이후 Hit(0ms) |
| **0단계 (위험 추적)** | `ICommandList::barrier()` | 배리어 & Validation 로그 | 프레임 배리어 시퀀스 및 상태 불일치 검출 |
| **2단계 (시간 전이)** | CPU `dt` 누적 (`LabApp`) | 일시정지, 회전 속도 | 프레임 독립적 회전 및 최소화 복귀 클램프 |
| **3단계 (관찰자 시점)** | `Matrix4x4::lookAt()` | 마우스 오빗·줌, FOV | 관찰자 위치·시야각 실시간 변화 |
| **4단계 (컬링·사영)** | 투영 Uniform, `PipelineDesc` | 원근/직교, 컬링, 와이어프레임 | 투영 왜곡 및 PSO 기반 컬링·와이어 전환 |
| **5단계 (이산화·MSAA)** | `sampleCount`, `pixelScale` | MSAA(1×/4×), 픽셀 확대 | 계단 현상과 4× MSAA 리졸브 직접 대조 |
| **6단계 (폐색·반투명)** | `depthTest`, `blendEnable`, 타겟 포맷 | Z-Test, 유리판 정렬, 감마 블렌딩 | 원근 붕괴, 반투명 깨짐, 선형/감마 명도 차이 |
| **7단계 (광학 해석)** | `SceneUniforms` | 실루엣/Lambert/PBR, 거칠기·금속성 | 재질 파라미터와 광원 각도별 하이라이트 |
| **8단계 (색 공간·양자화)** | `PostUniforms` | 노출, 톤매핑, sRGB 감마, 양자화 | HDR 클리핑, 감마 오류, 2-bit 컬러 밴딩 |
| **9단계 (시간 격리·VSync)** | `maxInFlight(1–3)`, `setVSync()` | In-Flight 슬롯, VSync, FPS/CPU/GPU | 하드웨어 프레임 페이싱 및 GPU 타임 실측 |

---

## 5. 백엔드별 구현 비교

| 항목 | Metal (`MetalRhi.mm`) | Vulkan (`VulkanRhi.cpp`) | Direct3D 12 (`Dx12Rhi.cpp`) |
| :--- | :--- | :--- | :--- |
| **플랫폼** | macOS (arm64) | Windows · Linux · macOS (MoltenVK) | Windows (x64) |
| **배리어 모델** | 드라이버 자동 추적 (no-op) | `VkImageMemoryBarrier2` (Sync2) | `D3D12_RESOURCE_BARRIER` (Transition) |
| **GPU 타임스탬프** | `GPUEndTime - GPUStartTime` | `vkCmdWriteTimestamp` (`VkQueryPool`) | `ID3D12QueryHeap` + Readback 버퍼 |
| **Uniform 전달** | `setVertexBytes` / `setFragmentBytes` | 프레임별 64KB Uniform 링 버퍼 | 프레임별 64KB Upload 링 버퍼 |
| **VSync 전환** | `displaySyncEnabled` 즉시 전환 | Present mode 조회 후 스왑체인 재생성 | `ALLOW_TEARING` + `SyncInterval(1/0)` |
| **셰이더 빌드** | MSL 소스 내장 후 런타임 컴파일 | GLSL 빌드 시 SPIR-V 컴파일 (`shaders/`) | HLSL 소스 내장 후 `D3DCompile` 컴파일 |
| **Validation 패널** | 미지원 (Xcode GPU Capture 안내) | RHI 자체 `[Barrier Mismatch]` 검출 | RHI 자체 `[Barrier Mismatch]` 검출 |
| **ImGui 통합** | `imgui_impl_metal` (`.mm`) | `imgui_impl_vulkan` (Dynamic Rendering) | `imgui_impl_dx12` (공유 SRV 힙) |
| **배포 패키징** | `.app` 번들 (`libSDL3` 내장 + ad-hoc 서명) | `.exe`/바이너리 + `SDL3` + `shaders/` | `.exe` + `SDL3.dll` + `Launch-*.cmd` |

---

## 6. 의도적 제외 범위 (Non-Goals)

- 렌더 그래프(Render Graph) 및 자동 배리어 추론
- 범용 바인딩 모델, Bindless 리소스, 동적 디스크립터 힙 관리자 (DX12 ImGui 공유 고정 SRV 힙 제외)
- 셰이더 리플렉션 및 런타임 셰이더 크로스 컴파일러 통합
- 머티리얼 애셋 시스템 및 glTF 등 외부 3D 모델 로더
- 컴퓨트 셰이더 패스 및 멀티스레드 커맨드 기록

---

## 7. 구현 현황 (`v0.1.5`) 및 향후 확장

- **구현 완료**: Thin RHI 3백엔드(Metal · Vulkan · Direct3D 12), 고정 2-Pass 렌더러, 0–9단계 인터랙티브 UI 및 10종 원클릭 프리셋, 3백엔드 GPU 타임스탬프 실측, OS별 더블클릭 실행 패키지 및 GitHub Actions 자동 릴리즈.
- **향후 확장 후보**: macOS SDK 기반 `Metal 4` 명시적 배리어 실험 백엔드, DX12 `Enhanced Barriers` 전환, Vulkan `VK_EXT_debug_utils` / DX12 `ID3D12InfoQueue` 실시간 네이티브 검증 콜백 연동.
