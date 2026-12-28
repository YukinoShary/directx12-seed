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
| 4 | Ray-traced hard shadows with direct-light visibility | Done |
| 4.5 | Shadow refinements: alpha-tested geometry, runtime shadow strength, configurable spotlight | Done |
| 5 | Soft shadows, temporal accumulation and spatial bilateral denoise | Done |
| 6 | Ray-traced ambient occlusion / one-bounce GI | Done |
| 7 | Ray-traced reflections | Planned |
| 8 | Water pass rewrite (replacement approach TBD) | Planned |

## Features

- DXR shadow pipeline: BLAS/TLAS, raygen/miss/hit-group pipeline, hard and soft shadows
  (5-sample spherical area light), per-instance alpha-tested geometry masks, temporal
  history with reprojection, and a 3x3 depth-aware spatial filter. The model shader applies
  the resolved visibility only to the direct spotlight diffuse/specular terms; ambient, GI
  and emissive light are no longer dimmed by a whole-HDR shadow composite.
- Configurable spotlight loaded from JSON and shown in a bottom-left control panel with
  sliders and editable numeric fields.
- Procedural night sky and moon, reflective water with a mirrored planar reflection pass,
  and a configurable alpha-blended glass wall. The water reflection has its own
  ray-traced shadow resolve so reflected surfaces are shadowed as well. The current water
  pass is a temporary implementation; it will be replaced by a different solution in a
  later stage.
- Linear HDR scene target with a tonemap pass, followed by the spotlight UI overlay.
- Static posed SDKMESH character with toon materials and ray-traced shadows.
- Ray-traced ambient occlusion and one-bounce diffuse GI for the main view: four
  cosine-weighted AO rays and two GI rays per pixel, per-subset material/geometry tables,
  temporal reprojection with four-tap depth/normal-validated history and a running average
  (up to 256 frames), plus four adaptive 5x5 a-trous spatial passes using surface-plane
  distance and world-normal weights. AO and GI keep separate histories, so a light edit
  only resets GI.
- Shared main-view first hit: the AO/GI primary raygen writes world normal, material /
  instance / geometry IDs and hit depth/distance to a shared buffer. The main shadow pass
  consumes that hit instead of tracing its own primary ray; the reflected-camera shadow
  pass keeps tracing its own primary because it has a different camera. With F1 off the
  main shadow pass falls back to its own primary ray.

Per frame:

```text
reflection pass (sky -> reflection RT shadow resolve -> model -> glass)
-> AO/GI pass (main camera primary -> publish shared first hit
               -> AO/GI -> temporal/history -> spatial a-trous -> linear resolved buffer)
-> main pass (main RT shadow resolve using shared first hit
              -> sky -> model with AO/GI + direct shadow
              -> water -> glass)
-> tonemap -> spotlight UI
```

## Project layout

```text
.
├─ src/          C++ sources: renderer, DXR passes, model/material loaders, config, UI
├─ shaders/      HLSL shaders; rt_shadow.dxil and rt_ao_gi.dxil are built by DXC at build time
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

- Camera: left-drag to orbit, right-drag to pan, mouse wheel to zoom. The eye is
  clamped above the water plane; at the limit, vertical orbit/pan/zoom stops while
  horizontal movement still works.
- F1 toggles the main-view ray-traced AO/GI pass for comparison.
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

The DXR shader libraries are compiled at build time with `dxc.exe` from the Windows SDK;
the other HLSL shaders are compiled at runtime. Ray tracing is gated on a DXR probe, so the
project still runs without DXR support.

## Limitations

- Stage 7 (RT reflections) is planned, not implemented.
- Stage 6 AO/GI is main-view only; the mirrored model keeps neutral AO/GI values.
- Ray-traced spotlight shadows are applied to the model's direct lighting only; the water
  surface, glass wall and sky do not consume the shadow visibility buffer.
- GI bounce albedo uses per-subset diffuse * ambient constants rather than diffuse textures,
  bounce hits do not trace shadow rays, and water/glass are not shaded with AO/GI.
  The water plane is a GI bounce surface with the same deep body colour as the water
  shader; its Fresnel reflection and ripples are not part of the diffuse bounce.
- The current water pass uses a planar reflection, not ray-traced reflection. It is a
  temporary implementation scheduled for a rewrite with a different solution (Stage 8);
  the GI water bounce uses the current water body colour and will be revisited then.
- The glass wall uses an analytic sky/moon reflection and is not in the TLAS, so it does not
  cast ray-traced shadows.
- Moonlight is a flat ambient term and does not cast shadows; the current character is a
  static posed mesh without runtime skeletal animation.

## Credits

Started from [DirectX 12 Seed](https://github.com/alaingalvan/directx12-seed) by Alain
Galvan. This project uses CrossWindow, CrossWindow-Graphics, DirectXTK12, GLM, and
DirectXMesh. See `license.md` for the repository license.
