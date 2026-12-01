# Lumen: a lighting engine for Clickteam Fusion 2.5
NOTE: This extension is made with Claude

Ambient darkness (any colour), many lights (optionally tinted), soft falloff, shadows from obstacles. Built on DarkEdif, Windows only, Direct3D 11
with a software fallback. The overlay object sits on a high layer; each light has a collision layer, and only
obstacles on that layer block it.

## How it works

Lights are rasterised on the CPU into a small **lightmap** (1, 1/2, 1/4 or 1/8 of window resolution) stored as a
single black surface with per-pixel alpha, which is drawn over the window in one GPU blit with smoothed stretching. DarkEdif's Surface API has no way to draw into a GPU texture or to
run shaders, so this is the efficient design it allows. Cost control:

* lights outside the window are skipped; each light's lightmap is cached and only rebuilt if it or an obstacle in
  its range changed; scrolling reuses the caches (the lightmap is aligned to the world, not the screen)
* shadows come from angular ray casting over a coarse obstacle grid, so cost does not grow with obstacle count
* in Direct3D 11 the GPU casts the shadow rays (a ray pass over a whole-frame obstacle map, patched where it changes) and
  shades the lightmap; in other display
  modes the visible part of the lightmap is written into memory and copied to the GPU as one texture, and only when it
  changed
* shadow casters: Active objects follow their image's transparency (read from Fusion's image bank); backdrops with
  obstacle type Obstacle or Platform are read from Fusion's background collision mask

The light calculation is split over the CPU's cores (worker threads owned by each Lumen object). Benchmark (core only, 1280x720, pixel size 4, 100 lights of radius 200, 300 obstacles): full rebuild about 21 ms
(was 38 ms), one moving light about 0.8 ms per frame, scrolling about 0.5 ms per frame.

## Repository layout

| Path | Contents |
| --- | --- |
| `core/` | portable C++17, no Fusion dependencies: lighting and backdrop scanning (`lumen.hpp/.cpp`), mask decoding (`lumen_mask.hpp`), direct writers (`lumen_direct.hpp`), GPU data and shader reference (`lumen_gpu.hpp`), Standard-mode compositor (`lumen_soft.hpp`) |
| `extension/` | the Fusion layer: `LumenExt.cpp`, `LumenState.hpp`, `LumenGfx.hpp`, and `gen_ext_json.py`, the single source of truth for actions, conditions, expressions, menus and properties |
| `ci/assemble.py` | copies the DarkEdif template, overlays our code and patches what the template needs |
| `.github/workflows/build.yml` | tests on Linux, builds the `.mfx` files on `windows-2022`, uploads them as an artifact |
| `tests/` | core tests and a mock of the DarkEdif API used to test the extension layer |
| `docs/` | `API.md` (generated reference) and `INSTALL.txt` (ships inside the artifact) |

## Getting a build

1. Create a GitHub repository and push this folder to it.
2. Open the **Actions** tab. A push to `main` or `master` starts **Build Lumen** automatically; **Run workflow**
   starts it by hand and offers two options (object access, SDK version).
3. When the run is green, open it and download the artifact **Lumen-extension**. It contains both `.mfx` files and
   `INSTALL.txt`, which also has the first Fusion test.
4. If the run is red, download **Lumen-build-diagnostics** (always uploaded) and send me the `out/logs` folder or the
   error text. It also contains `template-reference/`, the template's own files exactly as the runner saw them.
5. Push a tag such as `v0.1.0` to also publish a GitHub release with a zip.

`sh run_tests.sh` runs everything that does not need Windows or Fusion.

## What is verified and what is not

Verified here: the core (227 checks), the extension layer against a mock that enforces the real SDK's rules for
`Point`, `Rect`, `SetPixel` and `CopySection` and mirrors the image-bank, `sMask` and collision-mask-test declarations (229 checks), that the generated declarations match the C++ signatures,
and the assembly script against the real template's `Extension.hpp/.cpp`, `Edittime.cpp` and `DarkExt.json`.
Verified by a real CI build and a first run in Fusion: assembly, compile, link, `DarkEdifPreBuildTool`, loading in Fusion.

Checked against the SDK headers (written from the real declarations, not run in Fusion yet): per-pixel-alpha
rendering (`Surface(..., alpha = true)`, darkness written into the alpha plane (`GetAlphaBytes()` or `GetAlphaSurface()`; `SetPixel` moves colour only and `SetAlpha()` crashed in testing), `CopySection` with `BlitOptions::AntiAliasing`),
`Runtime.RunObjPtrFromFixed` / `FixedFromRunObjPtr`, `HeaderObject::get_X/get_Y/get_ImgWidth/...`, and Object action
parameters (`Params::Object`, delivered as `RunObject*`, once per selected instance).

Not verified:

1. Whether stretching a small alpha surface over the window works on the Direct3D frame (pixel size 2 and above).
2. Whether `DarkExt.json` accepts the parameter type spelled `"Object"` (the SDK's pre-build tool will say).
3. Backdrop shadows use the run header's `rh4ColMaskTestRect` (Fusion's background collision mask test). The first
   Fusion run showed it answers TRUE for FREE space; Lumen detects the meaning from the monotonic answers (a window
   versus points inside it) and can be forced with `Debug: backdrop test meaning`. Layer -1 = all and plane
   0 = obstacle / 1 = platform are from the Fusion SDK documentation. Without "Total collision mask" only what has been
   in the window is read.
4. Shadow shapes lock the bank image with `LockImageSurface`, copy it into a memory surface (alpha copied with
   `BLTF_COPYALPHA`, or the transparent colour set) and decode Fusion's `CreateMask` output of that copy. The bit order is measured at
   first use from a 32x2 probe surface with two known dots (the first guess, high bit of a little-endian 16-bit word,
   split shapes into strips in Fusion). In Direct3D 11 the bank image is a texture and
   its own `CreateMask` gave a near-empty mask (first Fusion run).
   DarkEdif's own `CreateFromImageBankID` + `GetCollisionMask` is not used: it loses the alpha (its copy starts with
   an opaque alpha plane and is blitted without copy-alpha) and its `CollisionMask::get_width/get_height` return the
   height and the byte size.
5. Scroll actions apply at the end of the tick, so a light may lag one tick behind a scroll.

Also from pull request 1 (verified against the SDK source): "On light created" is queued with `Runtime.PushEvent`
(generating it inside `Create light` crashed the runtime at random), and the editor build has no DarkEdif update check
(`ci/assemble.py` removes the template's `RunUpdateNotifs` call; `FusionSDK.props` then builds with
`USE_DARKEDIF_UPDATE_CHECKER=0`), which removes the "not added to DarkEdif version database" message.

## Diagnosing a crash

A hard crash shows no message, so Lumen writes its first steps to `%TEMP%\Lumen-debug-<game>.log` (80 lines at most;
the run before is kept as `-previous`); the last line names the step that crashed. Lumen tries its drawing methods in
order (GPU, direct, rectangles, then the two alpha-plane methods) and, with "Fall back after a crash" on, remembers in
`%TEMP%\Lumen-method-<game>.txt` which was tried and which was confirmed: a method that crashed is skipped on the next
start. Both files have their own checkbox under Performance; with both off Lumen writes nothing to disk. See
`docs/INSTALL.txt`.

## Stages

1. **Done:** overlay, ambient, lights, obstacle rectangles, object-attached lights, object shadow casters.
2. **Now:** shapes from the image bank, backdrop shadows, GPU drawing in Direct3D 11 and performance work.
3. Tune from real numbers (`DebugInfo$(`). Coloured and spot lights if wanted.

Editor properties (three always-visible headings: Ambient light, Shadows, Performance; see
`docs/API.md`; headings are Fusion "Group" rows, the blue section titles; "Folder" makes collapsible sections) were redone in one release; objects placed with an older build may need inserting again. DarkEdif hashes property titles and types, so
change them rarely and all at once. Combo boxes are read with `GetPropertyStr` (DarkEdif's `GetPropertyNum` rejects
them). The action menu is `ACTION_MENU` in `gen_ext_json.py` (nested groups, separators at both ends).
Identifier `LUMN` and all action, condition and expression IDs are stable from the first release; only append. Event-editor texts stay short; explanations go in the parameter prompts.
