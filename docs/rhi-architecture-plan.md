# Semantic RHI Cube — 아키텍처 및 인터랙티브 랩 기획서

> **상위 설계 기준**: [`rotating-cube-3d/docs/3d-rendering-semantics.md`](https://github.com/pargame/rotating-cube-3d/blob/main/docs/3d-rendering-semantics.md)
>
> 본 문서는 3D 가상 공간의 의미론적 0–9단계를 **Raw 3백엔드**(Metal · Vulkan · Direct3D 12)로 1:1 비교한 [`rotating-cube-3d`](https://github.com/pargame/rotating-cube-3d)의 후속 프로젝트로서, 세 네이티브 API 위에 **공통 Thin RHI**(Render Hardware Interface)를 설계하고 **문서의 핵심 개념(0–9단계)을 실시간 체크박스·슬라이더로 직접 켜고 끄며 검증하는 인터랙티브 렌더러**의 아키텍처 기획서입니다.

---

## 1. 프로젝트 목표와 역할 분담

| 프로젝트 | 정체성 | 외부 의존성 | 역할 |
| :--- | :--- | :--- | :--- |
| **`rotating-cube-3d`** (기존) | Raw 3백엔드 1:1 비교 기준선 | 0개 (순수 OS/API) | 각 그래픽스 API가 0–9단계 계약을 날것으로 어떻게 구현하는지 비교 |
| **`semantic-rhi-cube`** (본 프로젝트) | 의미론 기반 Thin RHI + 인터랙티브 랩 | `SDL3`, `Dear ImGui` | 상위 2-Pass 렌더러와 UI를 **1번만 작성**하고, 하부 `MetalRHI` · `VulkanRHI` · `Dx12RHI`에서 공통 실행 |

### 핵심 설계 원칙
1. **의미론 1:1 매핑**: RHI 인터페이스 메서드와 상태 구조체가 `3d-rendering-semantics.md`의 0–9단계 계약을 그대로 반영한다.
2. **투명한 저수준 노출**: 불변 PSO 교체(0단계 7번 계약), 명시적 배리어(0단계 8번 계약), In-flight 프레임 격리 및 VSync 제어(9단계)를 숨기지 않고 UI 컨트롤과 라이브 계측 패널로 드러낸다.
3. **미니 엔진화 경계 준수**: 학습·검증 목적에 불필요한 엔진 추상화(렌더 그래프, 범용 바인딩 등)는 의도적으로 배제한다.

---

## 2. 기술 스택 및 의존성 정책

| 계층 | 선택 | 채택 이유 및 규약 |
| :--- | :--- | :--- |
| **언어 · 빌드** | C++23 / CMake + Ninja | macOS(Clang) · Windows(MSVC) · Linux(GCC/Clang) 단일 빌드 체계 |
| **창 · 입력 · 이벤트** | **SDL3** | AppKit · Win32 · X11 창 생성과 마우스/키보드 입력을 1개 코드로 통일 |
| **인터랙티브 UI** | **Dear ImGui** (공식 백엔드) | UI 코드는 1번만 작성하고 최종 드로우는 `imgui_impl_metal` / `imgui_impl_vulkan` / `imgui_impl_dx12` 연결 (`ICommandList::native()` 탈출구 제공; macOS는 `imgui_impl_metal`용 `.mm` 1파일 포함) |
| **그래픽스 백엔드** | **Metal · Vulkan · Direct3D 12** | macOS=Metal(+로컬 개발용 MoltenVK 1차 검증 가능), Windows=DX12+Vulkan(100% 순수 네이티브), Linux=Vulkan |
| **셰이더 전략** | **3종 유지 (MSL · GLSL · HLSL)** | 기존 `rotating-cube-3d` 셰이더 자산 재사용 및 외부 크로스 컴파일러 CI 마찰 회피. 빌드 방식: **GLSL** → `glslc`/`glslangValidator`(SPIR-V), **HLSL** → `dxc`(또는 `D3DCompile`), **MSL** → 런타임 `newLibraryWithSource` 컴파일 |
| **좌표계 · Y축 규약** | 오른손 / NDC `z ∈ [0, 1]` | Pass 2 풀스크린 삼각형 포함 Vulkan Y축 반전은 **음수 Viewport 높이**(`height = -H`)로 통일해 3백엔드 UV 방향 일치 |
| **코어 수학 · 씬** | `include/core/` 재사용 | `Math3D`, `World`, `Observer`, `FrameUniforms` 기반으로 PBR/유리판 씬 확장 |

---

## 3. Thin Semantic RHI 인터페이스 설계

### 3.1. 핵심 타입 및 소유권

- **`IDevice` (인터페이스)**: 물리 GPU 탐색·어댑터 정보 조회, 논리 장치 보유, `IBuffer`·`ITexture`·`IPipelineState`·`ISwapchain` 생성, 고정 샘플러 2종(`linear-clamp`, `nearest-clamp`) 소유, GPU 타임스탬프 쿼리 및 `waitIdle()` 제공
- **`ISwapchain` (인터페이스)**: OS 창 표면 결합, 해상도/포맷/VSync 정책 관리, 창 리사이즈 또는 Vulkan present mode 변경 시 재생성(`recreate()`), VSync 전환(`setVSync()`)
- **`ICommandList` (인터페이스)**: 프레임별 명령 기록(`begin`, `end`, `beginRenderPass`, `endRenderPass`, `setPipeline`, `setUniform`, `setTexture`, `drawIndexed`, `barrier`, `writeTimestamp`, `native()`)
- **`IBuffer` (인터페이스)**: 정점·인덱스·유니폼 버퍼 및 초기화 시점 업로드(`upload()`)
- **`ITexture` (인터페이스)**: HDR/LDR 컬러 타겟(`RGBA16F` / `RGBA8_UNORM`), MSAA 컬러 타겟(`sampleCount: 1 | 4`), 깊이 버퍼(`Depth32F`)
- **`IPipelineState` (인터페이스)** + **`PipelineCache` (구체 유틸리티, 렌더러 소유)**: 불변 `PipelineDesc` 키 기반 캐시 (`Hit/Miss` 및 컴파일 소요 `ms` 계측)
- **`FrameSync` (구체 구조체, 렌더러/디바이스 소유)**: In-flight 프레임 슬롯(최대 3개 고정 배열) 단위 CPU↔GPU 펜스/세마포어 격리 및 슬롯 단위 지연 자원 해제 큐 보유

### 3.2. 포맷 · 바인딩 · 동기화 · ImGui 핵심 규약

- **스왑체인 포맷 (`BGRA8_UNORM` 통일)**:
  - `MTLPixelFormatBGRA8Unorm` / `VK_FORMAT_B8G8R8A8_UNORM`(+ `SRGB_NONLINEAR_KHR`, `vkGetPhysicalDeviceSurfaceFormatsKHR` 조회 후 미지원 시 `R8G8B8A8_UNORM` 폴백) / `DXGI_FORMAT_B8G8R8A8_UNORM`
  - 이유: ① `sRGB 감마 Off` 토글 구현(하드웨어 `_SRGB` 강제 인코딩 방지), ② DX12 flip-model 스왑체인 제약, ③ Dear ImGui UNORM 타겟 전제 충족
- **깊이 포맷 (`Depth32F` 단일 통일)**:
  - Apple GPU 미지원 및 스텐실 미사용으로 `D24S8` 제외. `Depth32F`의 `sampleCount`는 컬러 타겟과 일치시키며 리졸브 불필요(`store = DontCare`). macOS(M4 TBDR)에서는 MSAA 컬러·깊이 타겟에 `memoryless` 스토리지 옵션 허용.
- **Uniform 전달 (`setUniform`)**:
  - Vulkan push constant 최소 보장(128B) 한계를 피하기 위해 **프레임 슬롯별 Uniform 링 버퍼**로 통일 (Metal은 4KB 이하 `setBytes` 허용).
- **In-flight 슬롯(1–3)과 스왑체인 이미지 수 분리**:
  - 슬롯 변경 시 `waitIdle()`로 GPU를 완전히 drain한 뒤 전환.
  - Vulkan의 present 대기 세마포어는 프레임 슬롯이 아니라 **스왑체인 이미지별**로 할당(슬롯 변경 시 Validation 오류 방지). Metal은 `maximumDrawableCount`, DX12는 `SetMaximumFrameLatency`로 이미지 수 관리.
- **VSync 백엔드별 처리**:
  - **Metal**: `displaySyncEnabled` 속성 전환 (스왑체인 재생성 불필요)
  - **DX12**: 생성 시 `DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING` 포함, Present 시 `SyncInterval(1/0)` + tearing 플래그 전환 (재생성 불필요)
  - **Vulkan**: 지원 present mode(`FIFO` / `MAILBOX` / `IMMEDIATE`) 조회 후 대체 경로 적용 및 **스왑체인 재생성**
- **ImGui 통합 규약**:
  - Pass 2의 동일 렌더패스 안에서 풀스크린 드로우 직후 렌더링(`sampleCount = 1`, 양자화 시뮬레이션 비영향).
  - **DX12**: Pass 2 SRV와 ImGui SRV가 **고정 크기** shader-visible SRV 힙 1개를 공유 (`imgui_impl_dx12`의 `SrvDescriptorAllocFn` 콜백 연결, `RTVFormat = BGRA8_UNORM`).
  - **Vulkan**: `UseDynamicRendering = true` + `PipelineRenderingCreateInfo.colorAttachmentFormats` 일치, 스왑체인 재생성 시 `ImGui_ImplVulkan_SetMinImageCount` 재호출.
  - **Metal**: `ICommandList::native()`에서 현재 `MTL::RenderPassDescriptor`까지 노출해 `ImGui_ImplMetal_NewFrame`에 전달.

### 3.3. 리소스 배리어 모델 (5-State 텍스처 전용 Enum)

```cpp
enum class ResourceState {
    RenderTarget,
    DepthWrite,
    ShaderRead,
    Present,
    CopyDst
};
```

enum을 5개로 유지하기 위해 다음 **3가지 경계 규칙**을 명문화한다:
1. **텍스처 전용 + 최초 `Undefined` 내부 추적**: Vulkan 스왑체인(`VK_IMAGE_LAYOUT_UNDEFINED`) 및 DX12 `LAYOUT_UNDEFINED` 초기 전이는 백엔드가 내부 상태로 추적한다.
2. **MSAA 리졸브 전이 내부화**: `beginRenderPass(..., resolveTarget)` 호출 시 DX12의 `RESOLVE_SOURCE`/`RESOLVE_DEST` 전이는 백엔드가 내부 처리한다.
3. **버퍼 업로드 초기화 1회**: 정점·인덱스 버퍼 업로드는 초기화 시 1회(`waitIdle` 포함) 수행하며, DX12의 `COPY_DEST → VERTEX/INDEX_BUFFER` 전이는 백엔드 내부에서 완결한다.

- **`VulkanRHI`**: `VkImageMemoryBarrier2` (Synchronization2)에 1:1 매핑
- **`Dx12RHI`**: `D3D12_TEXTURE_BARRIER` (Enhanced Barriers)에 1:1 매핑
- **`MetalRHI`**: MVP(Metal 3)는 no-op 처리 후 UI에 `"드라이버 자동 위험 추적(Metal 3)"` 명시. Phase 3 선택 확장으로 macOS SDK 27.2 기반 **`MetalRHI4` 실험 백엔드** 검토.

### 3.4. 고정 2-Pass 렌더 경로 & 프레임 배리어 흐름

- **고정 바인딩**: 패스당 **Uniform 1개 + Texture/Sampler 1세트** 고정
- **프레임 배리어 흐름**:
  `Scene Target: RenderTarget → (MSAA 리졸브) → ShaderRead` ──▶ `Pass 2 (Swapchain: RenderTarget → 풀스크린 + ImGui) → Present`
- **Pass 1 — Scene Pass**:
  - 타겟: 기본 `RGBA16F` HDR 오프스크린 타겟 (`sampleCount = 1 | 4`, 저해상도 픽셀 확대 시 스케일 반영 재생성 + 프레임 슬롯 단위 지연 해제) + `Depth32F`
  - **선형 vs 감마 공간 블렌딩 대조**: 감마 블렌딩 토글 활성화 시 Scene 타겟을 `RGBA8_UNORM`으로 전환(PSO 포맷 키 변경·타겟 재생성)하고, Pass 1 셰이더가 감마 인코딩 값을 출력해 하드웨어 블렌딩이 감마 공간에서 일어나도록 유도한다. Pass 2는 입력을 선형 디코드 후 톤매핑한다(이 모드에서는 `> 1.0` HDR 값이 클리핑됨을 UI에 명시).
- **Pass 2 — PostProcess Pass**:
  - 입력: Pass 1 리졸브 결과 텍스처 (`nearest-clamp` / `linear-clamp` 고정 샘플러 선택)
  - 드로우: 풀스크린 삼각형으로 노출(Exposure) → 톤매핑(`Clamp / Reinhard / ACES`) → sRGB 감마 인코딩(`On/Off`) → 비트 양자화 시뮬레이션(`8/4/2-bit`) → 스왑체인(`BGRA8_UNORM`) 출력 + ImGui 오버레이

---

## 4. 0–9단계 매핑 매트릭스 (RHI ↔ 3백엔드 ↔ UI ↔ 체감 여부)

> **계측 및 하드웨어 한계 명시**:
> - Apple Silicon(M4)은 통합 메모리 구조이므로 스테이징 vs 공유 메모리 전환이나 배리어 누락이 화면 깨짐으로 즉시 드러나지 않을 수 있습니다. 0단계 항목은 **GPU 타임스탬프(`MTLCounterSampleBuffer` / `vkCmdWriteTimestamp2` / DX12 Query Heap), PSO 컴파일 시간(ms), Validation 메시지 패널**로 정직하게 드러냅니다.
> - 앱 내 Validation 메시지 실시간 패널은 **Vulkan(`VK_EXT_debug_utils`) · DX12(`ID3D12InfoQueue1`) 전용**이며, Metal은 외부 Xcode/CLI 검증 도구 안내로 대체합니다.

| 단계 | RHI API / 상태 | Metal / Vulkan / DX12 번역 | UI 컨트롤 (토글 · 슬라이더) | M4 / Windows 체감 여부 |
| :--- | :--- | :--- | :--- | :--- |
| **0단계 2번 (GPU 탐색)** | `IDevice::adapterInfo()` | `MTL::Device` / `VkPhysicalDevice` / `IDXGIAdapter` | 라이브 어댑터 정보 패널 (읽기 전용) | 양쪽 모두 즉시 확인 |
| **0단계 4번 (표면 재협상)** | `ISwapchain::recreate()` | `CAMetalLayer` / `VkSwapchainKHR` / `IDXGISwapChain` | 창 리사이즈 카운터 & 텍스처 재생성 로그 | 양쪽 모두 실시간 로그 확인 |
| **0단계 6번 (메모리 토폴로지)** | `IBuffer::upload()` | Shared Unified / Staging→VRAM / Upload→Default | 전송 경로 표시(통합 vs 스테이징) 및 업로드 시간 | M4는 통합 메모리 특성 표기, 외장 GPU Windows에서 스테이징 경로 체감 |
| **0단계 7번 (불변 PSO)** | `PipelineCache::getOrCreate(key)` | `MTL::RenderPipelineState` / `VkPipeline` / `ID3D12PipelineState` | PSO 캐시 Hit/Miss 카운터 & 컴파일 소요(ms) | 양쪽 모두 최초 Miss(ms) vs 이후 Hit(0ms) 체감 |
| **0단계 8번 (위험 추적)** | `ICommandList::barrier()` | Metal 3 자동(표시) / Vulkan Sync2 / DX12 Barrier | 배리어 호출 로그 & Validation 경고 패널(Vulkan/DX12 전용) | Validation 로그로 명확히 검증 (M4 화면 깨짐은 제한적) |
| **2단계 (시간 전이)** | `WorldState::update(dt)` | 공통 CPU 로직 (`FrameUniforms`) | `일시정지`, `회전 속도(0–3×)` | 양쪽 모두 즉시 시각 체감 |
| **3단계 (관찰자 시점)** | `Observer::viewMatrix()` | 공통 CPU 로직 (`FrameUniforms`) | 마우스 오빗·줌, `FOV(30°–100°)` | 양쪽 모두 즉시 시각 체감 |
| **4단계 (컬링·사영)** | `FrameUniforms`(투영) / `PipelineDesc`(컬링·와이어) | 투영은 Uniform; 컬링·와이어는 PSO 키 (`Vulkan`: viewport/scissor만 dynamic, `fillModeNonSolid` 활성; `Metal`: 와이어는 `setTriangleFillMode` 에뮬레이션) | `원근/직교`, `컬링(Back/Front/None)`, `와이어프레임` | 양쪽 모두 즉시 시각 체감 |
| **5단계 (이산화·MSAA)** | `PipelineDesc::sampleCount`, 저해상도 스케일 | `sampleCount(1/4)` MSAA 타겟 + 리졸브, 저해상도 Scene 타겟 + `nearest` 업스케일 | `MSAA(1×/4×)`, `픽셀 확대(1×/4×/8×)` | 양쪽 모두 계단 현상 ↔ MSAA 차이 즉시 체감 |
| **6단계 (폐색·반투명)** | `PipelineDesc::depthTest`, `blendEnable`, 타겟 포맷(`RGBA16F`/`RGBA8_UNORM`) | 불변 PSO 키 + 유리판 2장 드로우 순서 전환 + 선형/감마 블렌딩 타겟 전환 | `Z-Test(On/Off)`, `유리판 표시`, `깊이 정렬(On/Off)`, `선형 vs 감마 블렌딩` | 양쪽 모두 원근 붕괴·유리 깨짐·블렌딩 명도 차이 즉시 체감 |
| **7단계 (광학 해석)** | `SceneUniforms` (셰이더 분기) | MSL / GLSL / HLSL 동일 수식 | `실루엣 / Lambert / PBR`, `Roughness`, `Metallic`, `광원 회전` | 양쪽 모두 재질·하이라이트 즉시 체감 |
| **8단계 (색 공간·양자화)** | `PostUniforms` (Pass 2 셰이더) | 3백엔드 공통 풀스크린 패스 | `HDR 노출`, `톤매핑(Clamp/Reinhard/ACES)`, `sRGB 감마(On/Off)`, `양자화(8/4/2-bit)` | 양쪽 모두 클리핑·감마·밴딩 즉시 체감 |
| **9단계 (시간 격리·VSync)** | `maxInFlight(1–3)`, `ISwapchain::setVSync()` | `waitIdle()` 후 슬롯 전환 / Metal `displaySyncEnabled` · DX12 `ALLOW_TEARING`+`SyncInterval` · Vulkan 스왑체인 재생성 | `In-flight 슬롯(1–3)`, `VSync(On/Off)`, FPS & GPU 타임스탬프 그래프 | 양쪽 모두 실제 하드웨어 프레임 페이싱·지연 체감 |

---

## 5. 미니 엔진화 방지 — 명시적 제외 범위 (Non-Goals)

- 렌더 그래프(Render Graph) 및 자동 배리어 추론
- 범용 바인딩 모델, Bindless 리소스, 동적 디스크립터 힙 관리자 (단, DX12 ImGui용 **고정 크기** SRV 힙 1개 공유는 예외)
- 셰이더 리플렉션 및 런타임 셰이더 크로스 컴파일러 통합
- 머티리얼 애셋 시스템, glTF 등 외부 3D 모델 로더
- 컴퓨트 셰이더 패스, 멀티스레드 커맨드 기록
- 범용 리소스 수명 관리자 (프레임 슬롯 단위 지연 해제만 유지)

---

## 6. 단계별 구현 마일스톤

### Phase 1 — 최소 RHI 3백엔드 골격 확정 (회전 큐브 1개)
- **목표**: Metal · Vulkan · Direct3D 12의 기존 Raw 렌더러 코드를 `IDevice / ISwapchain / ICommandList / IPipelineState` 뒤로 재배치해 **인터페이스 재파괴 방지**
- **검증**:
  - macOS 로컬: `MetalRHI` 실행 + (선택적) MoltenVK + `vulkan-validationlayers`로 `VulkanRHI` 1차 검증
  - GitHub Actions CI: macOS(Metal) · Windows(DX12 + Vulkan) · Linux(Vulkan) 빌드 통과
  - Windows PC: `git pull` 후 순수 네이티브 `VulkanRHI` · `Dx12RHI` 실제 실행 검증

### Phase 2 — 2-Pass 확장 및 0–9단계 인터랙티브 UI 완성
- `RGBA16F`(및 감마 블렌딩용 `RGBA8_UNORM`) Scene Pass + MSAA(1×/4×) 리졸브 + Pass 2 PostProcess 셰이더(3종) 구현
- Dear ImGui 컨트롤 패널 + 0단계 라이브 모니터(어댑터·PSO 캐시 Hit/Miss·리사이즈 재협상·GPU 타임스탬프·Validation 패널) + 2–9단계 체크박스·슬라이더 전체 연동

### Phase 3 — 프리셋 및 선택 확장
- 원클릭 학습 프리셋(`Z-Test 붕괴`, `반투명 미정렬`, `선형 vs 감마 블렌딩`, `PBR 금속`, `HDR 클리핑 vs ACES`, `감마 오류` 등)
- `rotating-cube-3d` README 및 `docs/3d-rendering-semantics.md`와 상호 링크 연결
- (선택) macOS SDK 27.2 기반 **`MetalRHI4` 실험 백엔드**로 명시적 배리어 비교 경로 탐색
