# DirectX 12 Shader Playground

A personal DirectX 12 / HLSL shader playground built on top of
[DirectX 12 Seed](https://github.com/alaingalvan/directx12-seed). It is a small,
DXR-focused renderer where I implement and test rendering techniques one stage at a time.
Personal work in progress, not a production renderer.

## Stages

| Stage | Topic | Status |
| --- | --- | --- |
| 0 | DXR-capable device and command-list probe | Done |
| 1 | Expose the model's per-subset geometry | Done |
| 2 | Bottom-level acceleration structures (BLAS) | Done |
| 3 | Top-level acceleration structure (TLAS) and ray generation | Done |
| 4 | Ray-traced hard shadows and screen-space shadow composite | Done |
| 4.5 | Shadow refinements: alpha-tested geometry, runtime shadow strength, configurable spotlight | Done |
| 5 | Soft shadows, temporal accumulation and spatial bilateral denoise | Done |
| 6 | Ray-traced ambient occlusion / one-bounce GI | Planned |
| 7 | Ray-traced reflections | Planned |

## Features

- DXR shadow pipeline: BLAS/TLAS, raygen/miss/hit-group pipeline, hard and soft shadows
  (8-sample spherical area light), per-instance alpha-tested geometry masks, temporal
  history with reprojection, and a 3x3 depth-aware spatial filter.
- Configurable spotlight loaded from JSON and shown in a bottom-left control panel with
  sliders and editable numeric fields.
- Procedural night sky and moon, reflective water with a mirrored planar reflection pass,
  and a configurable alpha-blended glass wall.
- Linear HDR scene target with a tonemap pass, followed by the spotlight UI overlay.
- Static posed SDKMESH character with toon materials and ray-traced shadows.

Per frame:

```text
reflection pass (sky -> model -> glass)
-> main pass (sky -> model -> water -> RT shadow composite -> glass)
-> tonemap -> spotlight UI
```

## Project layout

```text
.
├─ src/          C++ sources: renderer, DXR passes, model/material loaders, config, UI
├─ shaders/      HLSL shaders; rt_shadow.dxil is built by DXC at build time
├─ config/       JSON defaults: spotlight.json, glasswall.json
├─ assets/       Local-only character model, material sidecar and textures
├─ external/     Submodules: CrossWindow, CrossWindow-Graphics, DirectXTK12, GLM
├─ build/        Generated build tree (not tracked)
├─ CMakeLists.txt
├─ readme.md
└─ license.md
```

`assets/` is deliberately omitted from the repository. The character model and textures
come from a modified *Punishing: Gray Raven* PMX model; I have not committed those model
assets or textures here. The full scene therefore requires placing the model, its material
sidecar, and textures into `assets/` locally.

## Controls and configuration

- Camera: left-drag to orbit, right-drag to pan, mouse wheel to zoom.
- Panel: drag sliders or click a numeric field. Enter/Tab commits, Esc cancels; clicking
  outside commits.
- `config/spotlight.json` stores position, target, color, intensity, range, cone angles,
  light radius and shadow strength. `config/glasswall.json` stores position, rotation,
  size, thickness, alpha, reflectivity and tint.
- Configs load at startup; panel edits are in-memory only. Run from the repository root so
  `config/` and `assets/` resolve.

## Build

Requirements: Windows 10/11 with a DXR-capable GPU and driver, Visual Studio with the
Desktop C++ workload, CMake, and Git.

```powershell
git clone --recurse-submodules https://github.com/YukinoShary/directx12-seed.git
cd directx12-seed

cmake -S . -B build -A x64
cmake --build build --config Debug

# Run from the repository root.
.\build\bin\DirectX12Seed.exe
```

The DXR shader library is compiled at build time with `dxc.exe` from the Windows SDK; the
other HLSL shaders are compiled at runtime. Ray tracing is gated on a DXR probe, so the
project still runs without DXR support.

## Limitations

- Stage 6 (RT AO / GI) and stage 7 (RT reflections) are planned, not implemented.
- Water uses a planar reflection, not ray-traced reflection.
- The glass wall uses an analytic sky/moon reflection and is not in the TLAS, so it does not
  cast ray-traced shadows.
- Moonlight is a flat ambient term and does not cast shadows; the current character is a
  static posed mesh without runtime skeletal animation.

## Credits

Started from [DirectX 12 Seed](https://github.com/alaingalvan/directx12-seed) by Alain
Galvan. This project uses CrossWindow, CrossWindow-Graphics, DirectXTK12, GLM, and
DirectXMesh. See `license.md` for the repository license.
