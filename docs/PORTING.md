# Porting Lumen to another Fusion runtime

Lumen is built in three layers. Only the last two are tied to Windows.

| Layer | Files | Tied to |
| --- | --- | --- |
| Engine | `core/` | nothing: C++17 and the standard library |
| Graphics card | `extension/lumen_gpu_d3d11.cpp`, `shaders/lumen_gpu.hlsl` | Direct3D 11 |
| Fusion | `extension/LumenExt*.{cpp,inl}`, `LumenState.hpp`, `LumenGfx.hpp`, `gen_ext_json.py` | DarkEdif, Fusion's Windows runtime |

## The engine (`core/`)

- Takes walls, objects and lights, and works out what each frame has to draw (`Engine::render` fills a `GpuFrame`).
- Has no platform code. Its worker threads are optional: `Engine::setThreads(0)` runs everything on the calling thread, for a runtime without threads.
- A C++ runtime (or WebAssembly) can use these files as they are. A JavaScript runtime must port them, and the tests in `tests/test_core.cpp` show what the port must do.

## The graphics card

- `lumen::GpuRenderer` (`core/lumen_gpu.hpp`) is the interface. A new runtime adds its own implementation, as `lumen_gpu_d3d11.cpp` does for Direct3D 11, and its own `create...Renderer` function.
- `shaders/lumen_gpu.hlsl` is the only shader source. Every pass has a C++ twin in `core/lumen_gpu.hpp`: `gpuReferencePixel`, `gpuReferenceRay`, and the global illumination and area light grids. The tests compare against these twins, so they define the picture.
- A WebGL 2 or WebGPU port translates the shader one pass at a time and checks each pass against its twin.
- Things the shader relies on:
  - integer textures: the obstacle map is 16 bits per cell;
  - 32-bit float render targets for the rays;
  - two render targets at once for heights;
  - texture arrays for light images;
  - a structured buffer for the tile light lists.
- `ci/check_gpu_interface.py` checks that the two sides agree on formats.

## The Fusion layer

- `gen_ext_json.py` is the single source of truth for the menus, IDs and properties. A JavaScript runtime needs the same IDs in the same order. After release they must not change.
- The parts in `LumenExt_*.inl` read Fusion's objects:
  - positions;
  - images and their transparency (`LumenExt_Casters.inl`);
  - the background collision mask (`LumenExt_Backdrops.inl`);
  - other extensions' collision masks (`FUSION_INTERNAL_ACCESS`).
- A port needs the same reads from the new runtime. Without one of them, that kind of shadow caster is missing.
- `LumenExt_Diagnostics.inl` (crash report, minidump) is Windows only. A port can leave it out: the actions then report that they are not available.
