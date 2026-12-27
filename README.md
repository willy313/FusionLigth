# Lumen: a lighting engine for Clickteam Fusion 2.5
NOTE: This extension is made with Claude

Ambient darkness (any color), many lights whose colors mix as light does, soft falloff, shadows from obstacles. Built on DarkEdif,
Windows only, and it needs the Direct3D 11 display mode (in any other mode it draws nothing and LastErrorMessage$( says
why). The overlay object sits on a high layer; each light has a Lumen layer, and only shadow casters on that layer block
it.

## How it works

The processor keeps a coarse **obstacle grid** (walls from objects, backdrops, rectangles and other extensions' masks)
and works out what changed each frame. The graphics card casts the shadow rays over a whole-frame copy of that grid
(patched where it changes) and a Direct3D 11 pixel shader shades the **lightmap** (1, 1/2, 1/4 ... of window
resolution). A second shader lays it over Fusion's frame: the picture is multiplied by the light, per color, and haze
and lens flares are added. Cost control:

* lights outside the window are skipped; a light's rays are cast again only when it or a wall in its reach changed;
  scrolling casts nothing again (the rays do not depend on the view); a scene that did not change is not drawn again,
  and neither is one where only lights off screen changed
* shadows come from angular ray casting over the obstacle grid, so cost does not grow with obstacle count
* every effect (soft shadows, haze, dust, area light, light spill, lens flare, global illumination) costs nothing while
  no light uses it
* shadow casters: Active objects follow their image's transparency (read from Fusion's image bank); backdrops with
  obstacle type Obstacle or Platform are read from Fusion's background collision mask

When the graphics card cannot cast the rays (a frame too large for one texture) the processor casts them, split over
its cores. Benchmark of the processor path (core only, 1280x720, pixel size 4, 100 lights of radius 200, 300 obstacles):
full rebuild about 6 ms, one moving light about 0.07 ms per frame, scrolling about 0.01 ms per frame.

## Repository layout

| Path | Contents |
| --- | --- |
| `core/` | portable C++17, no Fusion dependencies: lighting and backdrop scanning (`lumen.hpp/.cpp`), mask decoding (`lumen_mask.hpp`), GPU data and the shader's C++ reference (`lumen_gpu.hpp`) |
| `extension/` | the Fusion layer: `LumenExt.cpp` (with its parts by topic, `LumenExt_*.inl`, included by it), `LumenState.hpp`, `LumenGfx.hpp`, and `gen_ext_json.py`, the single source of truth for actions, conditions, expressions, menus and properties |
| `ci/assemble.py` | copies the DarkEdif template, overlays our code and patches what the template needs |
| `.github/workflows/build.yml` | tests on Linux, builds the `.mfx` files on `windows-2022`, uploads them as an artifact |
| `tests/` | core tests and a mock of the DarkEdif API used to test the extension layer |
| `docs/` | `API.md` (generated reference), `INSTALL.txt` (ships inside the artifact) and `PORTING.md` (what another runtime needs) |

## Getting a build

1. Create a GitHub repository and push this folder to it.
2. Open the **Actions** tab. A push to `main` or `master` starts **Build Lumen** automatically; **Run workflow**
   starts it by hand and offers a title for the build and another DarkEdif SDK version.
3. When the run is green, open it and download the artifact **Lumen-extension**. It contains both `.mfx` files and
   `INSTALL.txt`, which also has the first Fusion test.
4. If the run is red, download **Lumen-build-diagnostics** (always uploaded) and send me the `out/logs` folder or the
   error text. It also contains `template-reference/`, the template's own files exactly as the runner saw them.
5. Push a tag such as `v0.1.0` to also publish a GitHub release with a zip.

`sh run_tests.sh` runs everything that does not need Windows or Fusion.

## What is verified and what is not

Verified here (`run_tests.sh`): the core, the extension layer against a mock of the DarkEdif API and of the Direct3D 11
renderer (its pictures checked with `gpuReferencePixel`, the shader's maths in C++), that the generated declarations
match the C++ signatures, that the shader and the Direct3D 11 renderer agree on their data (`ci/check_gpu_interface.py`),
and the assembly script against the real template's `Extension.hpp/.cpp`, `Edittime.cpp` and `DarkExt.json`.
Verified by real CI builds and runs in Fusion: assembly, compile, link, `DarkEdifPreBuildTool`, loading and drawing in
Fusion.

Worth knowing (found in Fusion):

1. Backdrop shadows use the run header's `rh4ColMaskTestRect` (Fusion's background collision mask test). The first
   Fusion run showed it answers TRUE for FREE space; Lumen detects the meaning from the monotonic answers (a window
   versus points inside it). Without "Total collision mask" only what has been in the window is read.
2. Shadow shapes lock the bank image with `LockImageSurface`, copy it into a memory surface (alpha copied with
   `BLTF_COPYALPHA`, or the transparent color set) and decode Fusion's `CreateMask` output of that copy. The bit order is
   measured at first use from a 32x2 probe surface with two known dots. In Direct3D 11 the bank image is a texture and
   its own `CreateMask` gave a near-empty mask. DarkEdif's own `CreateFromImageBankID` + `GetCollisionMask` is not used:
   it loses the alpha and its `CollisionMask::get_width/get_height` return the height and the byte size.
3. Scroll actions apply at the end of the tick; the lightmap is placed at draw time, so it does not lag behind.
4. "On light created" is queued with `Runtime.PushEvent` (generating it inside `Create light` crashed the runtime at
   random), and the editor build has no DarkEdif update check (`ci/assemble.py` removes the template's `RunUpdateNotifs`
   call; `FusionSDK.props` then builds with `USE_DARKEDIF_UPDATE_CHECKER=0`).

## Diagnosing a crash

Lumen writes no files by default. "Create crash report" (Lumen debug) arms an unhandled-exception filter that writes a
text report and a minidump to the game's chosen path at a crash; the report text is kept ready in memory (refreshed once
a second) so the handler only calls CreateFile/WriteFile and MiniDumpWriteDump. "Create log file" writes the same state
once. See `docs/INSTALL.txt`.

## Notes for changes

Editor properties are grouped under Fusion "Group" rows (the blue section titles). DarkEdif hashes property titles and
types, so change them rarely and all at once, and raise `EXT_VERSION` in `gen_ext_json.py` when they change (Fusion then
upgrades placed objects). Combo boxes are read with `GetPropertyStr` (DarkEdif's `GetPropertyNum` rejects them).

The menus are `ACTION_MENU`, `CONDITION_MENU` and `EXPRESSION_MENU` in `gen_ext_json.py`. An event's ID is its place in
`ACTIONS`, `CONDITIONS` or `EXPRESSIONS`; until the first release those lists are kept in menu order (the self check
makes sure), so the IDs count down each menu. From the first release on (`RELEASED`), IDs never move: new entries go at
the end. In `extension/LumenExt_Events.inl` the events are defined in the same order. Event-editor texts stay short;
explanations go in the parameter prompts (at most 150 characters, and "percent" instead of the percent sign).
