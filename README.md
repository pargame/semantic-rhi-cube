# Semantic RHI Cube

3D 가상 공간의 의미론적 0–9단계 설계([`rotating-cube-3d`](https://github.com/pargame/rotating-cube-3d))를 **Thin RHI(Render Hardware Interface)**로 추상화해 **Metal · Vulkan · Direct3D 12** 위에서 단일 2-Pass 렌더러와 **실시간 인터랙티브 학습 UI(Dear ImGui)**로 실행하는 프로젝트입니다.

## 주요 기능 (0–9단계 실시간 대조)
- **0단계 라이브 모니터**: GPU 어댑터 정보, PSO 캐시 Hit/Miss & 컴파일 소요(ms), 창 리사이즈 재협상 카운터, 프레임 배리어 로그
- **2–3단계**: 회전 일시정지/속도, 마우스 드래그 오빗 카메라 · 휠 줌 · FOV 조절
- **4단계**: 원근/직교 투영 전환, 후면 컬링(`None/Back/Front`), 와이어프레임
- **5단계**: `1× / 4× MSAA` 토글, `1–8×` 저해상도 픽셀 확대(계단 현상 vs MSAA 직접 비교)
- **6단계**: `Z-Test(On/Off)`, 반투명 색유리 판 2장 깊이 정렬(`Back-to-Front` vs 역순 깨짐), 선형(`RGBA16F`) vs 감마(`RGBA8_UNORM`) 공간 블렌딩 대조
- **7단계**: `Silhouette / Lambert / Cook-Torrance PBR`, `Roughness`, `Metallic`, 광원 각도 조절
- **8단계**: HDR 광원 강도 · 노출, 톤매핑(`Clamp / Reinhard / ACES`), `sRGB 감마 인코딩(On/Off)`, `8/4/2-bit` 양자화 시뮬레이션
- **9단계**: `In-flight 프레임 슬롯(1–3)`, `VSync(On/Off)`, 실시간 FPS · CPU/GPU 프레임 타임

## 빌드 및 실행

### macOS (Metal 네이티브 / 선택적 Vulkan)
```bash
cmake -S . -B build/debug -G Ninja
cmake --build build/debug
./build/debug/semantic_rhi_cube.app/Contents/MacOS/semantic_rhi_cube --metal
open build/debug/semantic_rhi_cube.app          # Finder 더블클릭과 동일
```

### Windows (Direct3D 12 + Vulkan 네이티브)
```powershell
cmake -S . -B build -DENABLE_DX12=ON -DENABLE_VULKAN=ON
cmake --build build --config Release
.\build\Release\semantic_rhi_cube.exe --dx12
.\build\Release\semantic_rhi_cube.exe --vulkan
```

### Linux (Vulkan 네이티브)
```bash
cmake -S . -B build -G Ninja -DENABLE_VULKAN=ON
cmake --build build
./build/semantic_rhi_cube --vulkan
```

## 더블클릭 실행 패키지

`v*` 태그를 푸시하면 GitHub Actions가 OS별 패키지를 빌드해 [Releases](https://github.com/pargame/semantic-rhi-cube/releases)에 첨부합니다(일반 푸시/PR은 CI 아티팩트로만 업로드).

| OS | 파일 | 실행 |
|---|---|---|
| macOS (arm64) | `semantic-rhi-cube-macos-arm64.zip` | 압축 해제 후 `semantic_rhi_cube.app` 더블클릭 (`libSDL3` 내장, ad-hoc 서명) |
| Windows (x64) | `semantic-rhi-cube-windows-x64.zip` | `Launch-DX12.cmd` / `Launch-Vulkan.cmd` 또는 `semantic_rhi_cube.exe`(기본 DX12) 더블클릭 (`SDL3.dll`·`shaders/` 동봉) |
| Linux (x64) | `semantic-rhi-cube-linux-x64.tar.gz` | `semantic_rhi_cube` 실행 또는 `./install-desktop-entry.sh`로 앱 메뉴 등록 |

- macOS는 공증(notarization)되지 않은 빌드이므로 첫 실행 시 우클릭 → **열기**, 또는 `xattr -dr com.apple.quarantine semantic_rhi_cube.app`가 필요할 수 있습니다.
- `--validate`로 Vulkan validation layer / D3D12 debug layer를 켜서 실제 API 오용 메시지를 Validation 패널에 표시합니다(Debug 빌드는 기본 활성, 레이어가 설치돼 있지 않으면 끈 채로 실행).
- 셰이더(`.spv`)는 `SDL_GetBasePath()` 기준(실행 파일 옆 `shaders/`, macOS 번들 `Contents/Resources/shaders/`)으로 탐색하므로 작업 디렉터리와 무관하게 실행됩니다. ImGui 레이아웃(`imgui.ini`)은 사용자 설정 디렉터리에 저장됩니다.

로컬에서 동일한 패키지 레이아웃을 만들려면:
```bash
cmake -S . -B build/release -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build/release
cmake --install build/release --prefix dist/macos   # macOS: SDL3를 .app/Contents/Frameworks로 번들링 + 재서명
```
앱 아이콘은 `python3 tools/generate_icons.py`(Pillow)로 `assets/`에 재생성할 수 있습니다.

## 설계 문서
- **RHI 아키텍처 설계 문서**: [docs/rhi-architecture-plan.md](docs/rhi-architecture-plan.md)
- **상위 0–9단계 의미론적 설계**: [`rotating-cube-3d/docs/3d-rendering-semantics.md`](https://github.com/pargame/rotating-cube-3d/blob/main/docs/3d-rendering-semantics.md)
