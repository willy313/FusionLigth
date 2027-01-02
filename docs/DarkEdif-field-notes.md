# Building Clickteam Fusion extensions with DarkEdif: field notes

Nov 24, 2026 · @Wilhelm

## Purpose and how to use this

This document records what we learned building two Windows runtime extensions for Clickteam Fusion 2.5 with the DarkEdif SDK: a Tiled map loader (repo `TiledForFusion`) and Lumen, a 2D lighting engine with shadows (repo `FusionLigth`). It is written so another Claude can build a different extension without repeating our mistakes. The Lumen findings are in the sections from "Editor properties in detail" on; where they correct an earlier statement, the earlier statement says so. Treat it as field notes, not official documentation: everything here was verified either by a green CI build, by our mock tests, or by the user running the .mfx in Fusion. Items we could not verify are marked as such.

Read the workflow, project structure and Surface API sections before writing any code, and the pitfall checklist at the end before every release.

## Workflow: no Windows, no Fusion, one tester

A cloud Claude has no Windows machine and no Fusion. The loop that worked:

1. Keep the source in a private GitHub repo attached to the session (push access). Use `gh` for run status and logs.
2. A GitHub Actions job on `windows-2022` clones the DarkEdif SDK (`SortaCore/MMF2Exts`), assembles a project, builds with msbuild and uploads the `.mfx` files as an artifact. If the workflow only triggers on pushes to `main`, a development branch needs a manual `workflow_dispatch` run per build; check the trigger before waiting for a run that never starts.
3. Claude cannot download the artifact (the agent proxy blocks the blob host). The user downloads it from Actions, copies the files into Fusion's `Extensions` and `Data/Runtime` folders, and reports back.
4. After every push, poll `gh run list` and read `gh run view <id> --log-failed` for compile errors. Fix, push, repeat. A compile error costs about 3 minutes, a Fusion crash costs a full round trip with the user.

Consequences: unit-test everything that does not need Fusion (see Testing without Fusion), keep each change small, and always tell the user exactly what is untested in Fusion. Ask the user for the exact error text or a screenshot; Fusion error boxes are specific and usually name the cause.

Useful facts: the build artifact contains `MFX/Extensions/Unicode/<Name>.mfx` (editor) and `MFX/Data/Runtime/Unicode/<Name>.mfx` (runtime). Fusion must be closed when replacing them. An extension is identified by its four-character `Identifier` in `DarkExt.json`; two extensions with different identifiers and names can be installed side by side (we ship a normal and an experimental GPU build this way).

## DarkEdif project structure and CI assembly

DarkEdif is a C++ framework that generates the Fusion extension plumbing (`.mfx`) from a JSON description plus your C++ class. We used it instead of the raw Fusion SDK because it hides the RUNDATA/EDITDATA layout and exposes actions, conditions and expressions as plain member functions.

**Layout of a project** (a copy of the SDK's `DarkEdif/DarkEdif Template` folder, renamed):

- `Extension.hpp` / `Extension.cpp`: your class. The constructor calls `LinkAction(id, fn)`, `LinkCondition(id, fn)`, `LinkExpression(id, fn)`. IDs are the positions in `DarkExt.json`; the C++ signature must match the JSON parameter types (Integer=`int`, Float=`float`, Text=`const TCHAR*`).
- `DarkExt.json`: identifier, name, actions, conditions, expressions, menus, editor properties.
- `Edittime.cpp`, `Runtime.cpp`, `Common.hpp`: template files; mostly left alone.
- `Extension::Handle()` runs every Fusion tick and returns a `REFLAG` (return `REFLAG::DISPLAY` to ask for a redraw).
- Build configurations: `Edittime Unicode` (editor mfx) and `Runtime Unicode` (runtime mfx), platform Win32. A pre-build tool generates a call table from the JSON, so JSON errors fail the build early.

**How we assemble it in CI** (`ci/assemble.ps1`): copy the template folder to a new name, delete the Android/iOS/Mac/HTML5/Wua parts, rename every `DarkEdif Template` string, overlay our own source files, add extra source files to the `.vcxitems`, then patch what does not compile out of the box:

- The template's `Edittime.cpp` contains a deliberate `#error Add your drawing tech here`. Replace it (we draw only the extension icon in the editor, see the Surface section), uncomment `SetEditSize` and `GetObjectRect`, and set a sensible default `objSize`.
- `FusionSDKConfig.ini` with `WindowsXPCompatibility = false`; the XP toolset is not on the runner.
- Build with `msbuild "<proj>.Windows.vcxproj" /p:Configuration="Runtime Unicode" /p:Platform=Win32 /p:SolutionDir="<path>\\"` (SolutionDir must end in a backslash).
- Preprocessor defines are added with an unconditional `<ItemDefinitionGroup><ClCompile><PreprocessorDefinitions>` inserted after the `FusionSDK_AfterMSPropSheets.props` import. The template vcxproj has no per-configuration definitions to edit.
- Third-party C/C++ (we use pugixml and miniz) goes into the `.vcxitems`; C files need `<CompileAs>CompileAsC</CompileAs>`.

The display type is derived by the pre-build tool from the text of the `OEFLAGS` line in `Extension.hpp`. To produce a variant build, patch that line at assembly time rather than relying on a preprocessor switch.

## Display modes and the DarkEdif Surface API

**Display modes** (chosen by the `OEFLAGS` constant in `Extension.hpp`):

| Mode | Flags | How it draws | Use when |
| --- | --- | --- | --- |
| Simple | `SIMPLE_DISPLAY_EXT \| SPRITES \| BACK_SAVE`, `OEPREFS::BACK_SAVE` | Fusion owns one software surface (`surf`) sized from the object's editor size; you draw into it and return `REFLAG::DISPLAY` when `surf->GetAndResetAltered()` | Most extensions: one image, sprite effects and ink effects handled for you |
| Manual | `MANUAL_DISPLAY_EXT \| SPRITES \| BACK_SAVE \| NEVER_KILL \| NEVER_SLEEP` | Fusion calls `Display()` each frame; you blit to the frame surface from `Surface::CreateFromMainWindow(rhPtr)`; also implement `GetZoneInfos`, `GetDisplaySurface` (return null), `GetCollisionMask` | Many sprites or tiles drawn from GPU textures; custom clipping |

Simple mode allocates the surface with `Runtime.SetSurfaceWithSize(w, h)` (does not exist in manual mode). Object size in the editor lives in `edPtr->objSize`, which exists only when the display type is above ANIMATIONS.

**Surface kinds.** `Surface(rhPtr, needBitmapFuncs, needTextFuncs, w, h, alpha)`: with `needBitmapFuncs=true` you get a CPU (software) surface with pixel access; with both false you get a GPU texture (HWA, only in Direct3D display modes) with no `GetPixel`/`SetPixel`. Blits from CPU to GPU surfaces work but upload each time; blits from GPU textures into the frame surface are batched by the driver. `Surface::CreateFromFilePath(ext, path, needBitmap, needText, alpha)` loads PNG/BMP files; `DarkEdif::MakePathUnembeddedIfNeeded(ext, path)` resolves paths for files embedded in the exe.

**What works.** `FillImageWith(SurfaceFill::Solid(color))`, `SetTransparencyToColor`, `CopySection(srcRect, dest, destRect, transparent, BlitOptions::None, BlitOperation::Copy|Blend, coef)` (Rect is left/top/right/bottom; Blend coefficient is 0 to 128; source and destination rectangles must be the same size and the source must not be the destination), `GetPixel`/`SetPixel` (pass `includeAlpha=false`), `GetWidth`/`GetHeight`, `ReverseImage(bool x)` (works on GPU textures but logs a spurious error and returns false even on success; ignore the return value), `GetAndResetAltered`, `WasAltered`.

**What throws "Not implemented" and crashes Fusion** (we found this the hard way): `DrawRectangle`, `DrawLine`, `DrawEllipse`, `DrawPolygon`, `FillSectionWith`, `CopySectionInternally`, `CopyTo`. A 1x1 surface stretched with `CopySection` is a workable filled rectangle. For editor display we draw nothing and let Fusion show the extension icon.

**DarkEdif calls that abort instead of returning an error.** Many DarkEdif wrappers report failure with `LOGF`, which ends the application. `GetAlphaBytes()` aborts if the alpha plane cannot be locked, and wrapping an 8-bit alpha surface (`GetAlphaSurface()`) aborts with "Unexpected depth 8". When a call can fail, use the raw `cSurface` call (`surf->LockAlpha()`, which returns null) behind `FUSION_INTERNAL_ACCESS` and handle null yourself.

**Colour handling.** `ColorRGB(r,g,b)` returns `0xFF000000 | b<<16 | g<<8 | r`. `FillImageWith` logs an error if the colour has alpha byte 0 and any other byte nonzero, so mask transparent key colours with `& 0x00FFFFFF` when passing them to `SetTransparencyToColor`. For a software surface we use magenta (255,0,255) as a colour key instead of an alpha channel.

## Fusion runtime internals: frame, scrolling, position

Most runtime state is reachable through `rhPtr` (`RunHeader*`) and `rdPtr` (your object). Public accessors are safe; the raw fields are protected unless you define `FUSION_INTERNAL_ACCESS` (we add it to the project's preprocessor definitions, and Phi Object does the same). Everything below was read from the DarkEdif headers (`MMFWindowsMasterHeader.hpp`) and only partly confirmed in a running Fusion, so guard every write.

- **Window origin (camera).** `rhPtr->get_WindowX()` / `get_WindowY()` give the frame pixel at the top-left of the visible window. A "scroll to" action does not apply at once: the target is queued in `rhPtr->rh3.rh3DisplayX/Y` with `rh3.rh3Scrolling & RH3SCROLLING_SCROLL` set, and applied at the end of the tick. Reading the queued value (clamped to `rhLevelSx - rh3WindowSx`) avoids drawing one tick behind.
- **Window size.** `rhPtr->rh3.rh3WindowSx/Sy`.
- **Frame size.** `rhPtr->rhFrame->hdr.Width/Height`, mirrored in `rhPtr->rhLevelSx/Sy` and `rhFrame->VirtualRect.right/bottom`. Our "set frame size" action checks that these agree before writing, shifts `rh3XMaximum/YMaximum` and the `...Kill` limits by the size change, and sets `RH3SCROLLING_REDRAWALL`. If the fields disagree it does nothing and reports a message. Fusion's own "Set frame width/height" action with a pixel size expression is the safe fallback.
- **Moving the object.** Use `Runtime.SetPosition(x, y)`; do not write `hoX/hoY` yourself. `rdPtr->get_rHo()->get_X()/get_Y()` read the position. `hoRect` is the on-screen rectangle (window coordinates).
- **Objects are killed or put to sleep when far from the frame.** An extension that parks itself outside the frame can be destroyed. Either keep it inside the frame (we clamp the position) or set `OEFLAGS::NEVER_KILL | NEVER_SLEEP`.
- **Scroll strategy for big images.** Do not reposition and redraw every tick. Draw a surface larger than the window (we use a 96 pixel margin on every side) at a fixed frame position, let Fusion scroll it, and only move and redraw it when the window gets within a quarter of the margin from its edge.

A user-facing lesson: tile counts and pixel sizes are different quantities. The user once set the frame size from `MapWidth(` (tiles) and got a tiny frame. Name expressions with their unit (`MapPixelWidth(`) and say so in the action text.

## DarkExt.json, properties, menus and compatibility

We generate `DarkExt.json` from a small Python script (`extension/gen_ext_json.py`) so IDs, titles and menus stay consistent, and the test suite checks the result against the C++ signatures.

- **Parameter types:** `Integer`, `Float`, `Text` (`the only ones we used; other types exist but we did not verify them`). Expression titles end with `(` and returns are `Integer`, `Float` or `Text`; a text expression name conventionally ends with `$(`. Action titles use `%0`, `%1` for parameters and must reference parameters that exist.
- **Parameter text length:** a parameter's text is also the title of Fusion's expression editor for it. A long one shows an empty title (204 and 219 characters were empty; 140 showed). Lumen keeps them at 150 or less (`MAX_PARAM_TEXT`, checked by the self check).
- **Menus:** `ActionMenu`, `ConditionMenu` and `ExpressionMenu` all accept nested submenus in the same format: `["Submenu name", [id, "Name"], [id, "Name"], ...]`. Without a menu array Fusion shows a flat list, which users dislike when an extension has dozens of expressions. Group by topic; keep IDs unchanged when regrouping, and add a test asserting every ID appears in the menu exactly once.
- **Triggered conditions** (like "On object") fire with `Runtime.GenerateEvent(conditionId)`; looping over data from an action means setting a current-item field, generating the event for each item, and exposing `Current...` expressions that read the field.
- **Editor properties** (the Properties pane) are read in the constructor with `edPtr->Props.IsPropChecked("Name"sv)`, `GetPropertyStr` and `GetPropertyNum` (see "Editor properties in detail" for each type). **Adding a property to an extension that already has objects in the user's frames breaks those objects**: the stored data has no such property and Fusion shows `IsPropChecked() error; property name "X" does not exist` at run time. We shipped this bug once. Rules: do not add or rename properties after release unless you accept that users must delete and re-place their objects; prefer new behaviour as an action with a sensible default; if a property is essential, tell the user to recreate the object.
- Identifier is four characters and unique per extension. Changing it makes Fusion treat the extension as a different one and orphans existing objects.
- Keep action, condition and expression IDs stable once released (Lumen: set `RELEASED` in gen_ext_json.py at the first release; the self check then fails if a released entry is removed or moved). Before release, Lumen removed its 12 hidden placeholder and replaced actions in one go (every existing event had to be made again); append new ones at the end. Removing an action shifts every later ID, so old events silently call a different action; changing an action's parameters breaks the events that use it. During experimentation this is acceptable if the user deletes and re-inserts the object (which also deletes its events).

## Testing without Fusion

Keep the logic in a portable core with no Fusion or DarkEdif dependencies (ours is `core/`: a Tiled loader in plain C++17). Unit-test it on Linux with clang (we run 223 checks against generated data files).

For the extension layer we compile the **real** `Extension.cpp`, `Actions.cpp`, `Conditions.cpp` and `Expressions.cpp` against a small mock of DarkEdif (`tests/mock/Common.hpp`, `DarkEdif.hpp`): a software `Surface` that records pixels, a `Runtime` that records events and positions, a `RunHeader` with settable window origin, and `LinkAction/LinkCondition/LinkExpression` macros that record each function's signature. The test script then:

- checks every C++ signature against `DarkExt.json` (type letters `i f s` and parameter counts), so a mismatch fails in seconds instead of in Fusion;
- renders and compares exact pixels (flips, clipping, opacity, camera offsets, tile edits);
- compiles the same sources a second time with `-DMOCK_MANUAL` to exercise the manual display path and checks it matches reference pixels from the simple path.

`run_ext.sh` copies the sources to a temp folder and rewrites `#ifdef _WIN32` to `#if 1` so the Windows constructor compiles on Linux. Write tests for every new API call you add to the mock, and mirror real behaviour only where you have read the DarkEdif source.

What the mock cannot tell you: whether a DarkEdif call is implemented or throws, real Fusion field semantics, and real performance. For those, read the DarkEdif source (`DarkEdif/Lib/Shared/SurfaceMultiPlat.cpp`, `Inc/Windows/MMFWindowsMasterHeader.hpp`) before using a call, and look at other open-source extensions.

## Performance lessons

Our first version redrew the full visible map every tick while scrolling and dropped from 60 to 30 fps. These changes helped, in order of how sure we are:

1. **Turn off per-call logging.** DarkEdif logs a warning in `Surface::CopySection` for almost every call, and the default log level in release builds still includes warnings. Define `DARKEDIF_LOG_MIN_LEVEL=6` (errors only) in the project. We found this by reading the source; the user has not yet measured its effect alone.
2. **Redraw only when something changed.** Do not redraw every tick because an animation clock moved. Compute when the next animated frame actually changes and redraw then.
3. **Cache what does not change.** We bake static tile layers into 256x256 pixel software chunks (keyed by layer, chunk x, chunk y; empty chunks cached as empty; at most 400 chunks, least recently used evicted; chunks invalidated when a tile is edited). Scrolling then bakes only newly revealed chunks and blits a few large rectangles instead of thousands of tile blits. The user called this a big improvement. Animated tiles are drawn live on top of their layer.
4. **Make lookups O(1).** Replace linear searches in per-tile paths with index vectors.
5. **Avoid moving the object every tick** (see the scrolling strategy above).
6. **GPU path (confirmed working in Fusion with Direct3D 11, see the GPU display lessons section).** Load tilesets with `needBitmapFuncs=false` so they are GPU textures and blit them straight into `CreateFromMainWindow(rhPtr)` from `Display()`, as the open-source TileMapViewport extension does (`github.com/clickteam-plugin`). Return `REFLAG::DISPLAY` every tick. Per-tile calls still cost CPU time, so measure before assuming it beats the cache.

No profiler was available, so each of these was a reasoned guess. If you can, add a timing counter (`std::chrono`) around the render path and have the user report numbers.

## Pitfall checklist

Mistakes we made, each cost at least one round trip with the user:

| Mistake | What happened | Rule |
| --- | --- | --- |
| Called `Surface::DrawRectangle` in the editor display | Fusion crashed as soon as the object was placed | Never call Draw\*/Fill-section functions; check the DarkEdif source for `throw std::runtime_error("Not implemented")` before using any Surface call |
| Template `#error Add your drawing tech here` | First CI build failed | Patch `Edittime.cpp` in the assembly script |
| Passed `includeAlpha=true` to GetPixel/SetPixel on surfaces without alpha | Error logs and wrong colours | Pass `false` unless the surface has an alpha channel |
| Added an editor property in an update | `IsPropChecked() error; property name ... does not exist` for existing objects | Never add properties to a released extension; use actions |
| Redrew and repositioned every tick while scrolling | Uncovered strips at the edges (the object lagged the window by one tick) and 30 fps | Oversized fixed surface with a margin; redraw rarely |
| Animation clock compared on a 16 ms step | A full redraw nearly every tick whenever an animated tile was visible | Redraw when the displayed frame actually changes |
| Used `MapWidth(` (tiles) to set a pixel frame size | Tiny frame | Provide pixel-size expressions and name them clearly |
| Windows `min`/`max` macros | Template compile errors | Write `(std::min)(a, b)` or `(std::max<long>)(a, b)` in portable headers |
| Guessed the mock matched Fusion | Tests passed, Fusion crashed | The mock proves your logic, not the SDK; read SDK source for every call |

Before handing a build to the user:

- Tests pass locally, CI is green for both configurations, and the JSON matches the C++ signatures.
- No new editor property, no changed identifier, no renumbered IDs.
- Every Surface and runtime-internal call used is confirmed implemented in the SDK source, and any internal write is guarded by a consistency check with a fallback message.
- The hand-off message says what is verified, what is untested in Fusion, where to download the artifact, and exactly what to report back (error text, screenshot, frame rate).

Useful open-source references: `github.com/SortaCore/MMF2Exts` (DarkEdif SDK and templates), `github.com/clickteam-plugin` (many extensions, including TileMapViewport), the Phi Object extension in the SDK (uses `FUSION_INTERNAL_ACCESS`).

## GPU (manual display) lessons

These were confirmed by the user running the build in Fusion 2.5 with the display mode set to Direct3D 11. The first attempts showed a white screen; it took four diagnostic rounds to find the cause.

- **Manual display needs an object size.** With `MANUAL_DISPLAY_EXT`, nothing in DarkEdif gives the run object a width and height (simple mode does it through `SetSurfaceWithSize`). Fusion then never calls `Display()` for the object: `Handle()` ran 181 times and `Display()` zero times. Fix: in the constructor call `rdPtr->get_rHo()->SetSize(edPtr->objSize.width, edPtr->objSize.height)`. After that, `Display()` ran on every frame.
- **What works once it is called.** `Surface::CreateFromFilePath(ext, path, false, false, alpha)` loads a tileset as a GPU texture with the expected size. Blitting rectangles of it with `CopySection` straight into `Surface::CreateFromMainWindow(rhPtr)` works. We pass `BlitOptions::CopyAlpha` for textures. A 640x480 window drew about 1,570 tile blits per frame (1.75 million blits over 1,116 frames, none failed). A 1x1 software surface stretched with `CopySection` fills a rectangle on the GPU frame.
- **Camera.** In `Display()` read `rhPtr->get_WindowX()/get_WindowY()` (the real window origin at draw time) instead of caching a camera in `Handle()`. That removes the one-tick lag. The object is moved to the window origin in `Handle()` only so Fusion keeps treating it as on screen.
- **Flags used for the GPU variant:** `MANUAL_DISPLAY_EXT | SPRITES | BACK_SAVE | NEVER_KILL | NEVER_SLEEP`. `GetDisplaySurface()` returns null. Whether `NEVER_KILL/NEVER_SLEEP` were needed is not isolated.
- **Still untested in Fusion:** mirrored-texture flips (`ReverseImage`) and the diagonal-flip fallback, CPU versus GPU frame-rate numbers, and drawing when the frame is offset inside a larger window.

**How to debug an extension you cannot run.** Add a text expression that returns counters, and have the user show it in a text object: calls to `Handle()` and to `Display()`, frame surface size, number of successful and failed blits, whether the map is loaded, the drawn region and camera. Comparing Handle and Display counts located the fault in one round. Also draw a small coloured status square from the draw routine itself (different colours for "no data loaded" and "loaded but nothing drawn"), which needs no events at all. Ask the user to test one extension at a time.

**Two similar extensions in one frame confuse results.** With the standard and the GPU build both in the scene, the user saw a purple screen that came from the unused standard object's colour-key surface, and we misread it as the map background. When comparing variants, put only one in the scene.

## More lessons: alpha, flips and the display surface

- **GetPixel/SetPixel move colour only, not alpha.** Building a flipped copy of a tileset pixel by pixel left the alpha plane unflipped: the tile was mirrored but its transparency was not, and the hidden colour under transparent pixels showed as a purple background. Fix: flip with `ReverseImage(true/false)` on a second copy of the whole image (it keeps alpha, on CPU surfaces and GPU textures alike) and mirror the source rectangle (`x' = width - x - tileWidth`). Only a diagonal flip needs a per-pixel copy; then also copy the alpha plane through `GetAlphaBytes()` and `GetAlphaPitch()` (check `HasAlpha()` first).
- **Compare builds by measurement, not guesses.** On a large map, the GPU build hit the 1000 fps cap Fusion lets you display, while the CPU build with the chunk cache ran just under 900 fps stationary and about 750 fps while scrolling. The chunk cache is good enough for most projects; the GPU build has more headroom.
- **Colour-keyed CPU surfaces cannot show partial transparency.** A software display surface with a key colour blends semi-transparent pixels with the key colour (a purple fringe with magenta). Either set a real background colour, or use GPU textures, which composite alpha properly.
- **`SetSurfaceWithSize` may be called only once per object.** DarkEdif aborts on a second call (`Don't double-setup the Extension display`). Decide the surface size in the constructor and never resize it later (we had code that would have crashed when a user toggled a setting at run time; we found it by reading the source). Make the mock throw in the same situation so tests catch it.
- **Read the library source for every call you rely on, not only the ones that look risky.** Both the double-setup abort and the alpha behaviour were visible in the DarkEdif source before they could hurt the user.

## Editor properties in detail (Lumen)

Type names must match DarkEdif's list exactly (`Names[]` in `Inc/Shared/Edif.hpp`), and each type has its own JSON fields (read in `Lib/Shared/DarkEdif.cpp`):

| Type | JSON | Read with | Notes |
| --- | --- | --- | --- |
| `Checkbox` | `DefaultState`: true/false | `IsPropChecked` | |
| `Edit slider`, `Edit spin` | `Minimum`, `Maximum`, integer `DefaultState` | `GetPropertyNum` | spin is a number field with arrows |
| `Color` | integer `DefaultState` (COLORREF, 0x00BBGGRR) | `GetPropertyNum`, cast to int | |
| `Combo Box` | `Items`, `DefaultState` = an item's text | `GetPropertyStr` | `GetPropertyNum` rejects combo boxes with a fatal error. The value is stored as the item's text: changing an item's text makes stored values invalid |
| `Group` | `Title` | nothing | the blue, always-visible section heading other extensions show |
| `Folder` / `FolderEnd` | `Title` / nothing | nothing | a collapsible section (users disliked the accordion) |
| `Text` | `Title`, optional `DefaultState`, `Bold` | nothing | a plain static row |

- DarkEdif hashes property titles and types (not `Info`), so help text can change freely; renaming, retyping, adding or removing a property may break placed objects. Batch property changes into one release.
- **Raise `Extension::Version` with any property change.** Fusion calls DarkEdif's `UpdateEditStructure` only when an object's saved version is older than `Extension::Version`; DarkEdif then matches the old properties by title and gives new ones their JSON default (`Lib/Shared/DarkEdif.cpp`: "Added new property since last smart ext version? Delegate to JSON"). Lumen's first property addition kept version 1, so nothing upgraded and placed objects broke. Lumen keeps the number in `EXT_VERSION` (gen_ext_json.py) and `ci/assemble.py` writes it into Extension.hpp.
- **An object with a size in the editor also needs `EDITDATA::MigrateMiddle`.** DarkEdif copies the properties, but what stands before them (`objSize`) only through this function: its automatic check compares `offsetof(objSize)` with `offsetof(Props)`, which never match. Without it an older .mfa fails with "EDITDATA upgrade failed ... No MigrateMiddle function". Seen and fixed this way in TiledFusion; `ci/assemble.py` adds it to the template's Common.hpp, and a `static_assert` in LumenExt.cpp fails the build when it is missing.
- **Fusion 2.5+'s Output window** (the debugger's second pane): `FusionDebugger.CF25PlusLog(_T("%s"), text)`. It formats into 1024 characters, so cut longer texts first, and never pass a text as the format. It does nothing in a built game or without 2.5+.
- **The number of the running event**: `DarkEdif::GetCurrentFusionEventNum(ext)` (-1, or 65535, = none). Ask only inside actions, conditions and expressions: in Handle and Display Fusion may still hold the last event. Whether it is the line number the event editor shows with comments and groups, or for global events and behaviors, is not verified yet.
- Fusion pre-fills number parameters of new actions with 0, so design numbering so that 0 is the common case (Lumen layers start at 0).
- An action parameter of type `Color` reaches the action through DarkEdif's generic parameter path (`GetStringParam`), which we did not verify; we used three integer parameters (R, G, B) instead.
- Menus: `"---"` is a separator line; submenus nest at least three levels deep without trouble.

## Event behaviour that bit us (Lumen, all seen in Fusion)

- **Object parameters with several instances.** Fusion runs the event's whole action list with the first instance of each object parameter, then repeats only the object actions for the remaining instances, after the other actions have run (the run header's `rh2ActionLoop`). So "Set default layer 2 / Add object / Set default layer 1" put only the first instance on layer 2. Never rely on extension state that other actions in the same event change around an object action: make the value a parameter of the object action.
- **Generating a trigger from inside an action** (`Runtime.GenerateEvent`) crashed the runtime at random when done at Start of Frame (found by an outside contributor). `Runtime.PushEvent` queues it to run after the actions; DarkEdif's source calls generating from an action unintended use.
- **Which one is a pushed event about?** `PushEvent(id)` is `CallRunTimeFunction2(hoPtr, RFUNCTION::PUSH_EVENT, id, 0)`: that last number comes back in `rhPtr->rhCurParam[0]` while the event runs (per the SDK's comments). Lumen sends a ticket number there, so three lights made in one event give three "On light created" events, each with its own light ID. It only accepts numbers it handed out itself.
- **A text expression must return its own copy** (`Runtime.CopyString`): DarkEdif passes the address on as it is, so with one shared buffer two texts in one event both show the second one.
- **Restart the current frame.** DarkEdif's `Surface::CreateFromMainWindow` wraps the frame surface once per run in a static. After a frame restart nothing drawn there was visible. Fetch the current surface on every draw, `WinGetSurface((int)Edif::SDK->mV->mvIdEditWin)`, and wrap it again with the public `Surface(rhPtr, cSurface*, true)` constructor when the pointer changes (call `CreateFromMainWindow` once anyway: it fills DarkEdif's driver info).
- **The DarkEdif update checker** shows "Extension ... not added to DarkEdif version database" at every editor start. Delete the template's `DarkEdif::SDKUpdater::RunUpdateNotifs(...)` line from `Edittime.cpp` (the assembly script does it); `FusionSDK.props` then builds with `USE_DARKEDIF_UPDATE_CHECKER=0`.

## Reading images and collision masks (Lumen)

- **`Surface::CreateFromImageBankID` loses the transparency**: it creates a surface whose alpha plane is filled opaque and blits without copy-alpha. Its `CollisionMask` getters are also swapped (`get_width()` returns the height, `get_height()` the byte size).
- Lock the bank image yourself: `LockImageSurface(rhPtr->rhIdAppli, imageId, cs, (int)LockImageSurfaceMode::ReadBlitOnly)` ... `UnlockImageSurface(cs)`. An Active's current image is `rCom::rcImage`.
- In Direct3D modes the bank image can be a texture, and its own `CreateMask` gave a near-empty mask. Copy it into a memory surface you own first: `GetSurfacePrototype(&proto, 24, (int)SurfaceType::Memory, (int)SurfaceDriver::Bitmap)`, `Create(w, h, proto)`, then `CreateAlpha()` (alpha images) or `SetTransparentColor(bank.GetTransparentColor())` (colour-key images), then `bank.Blit(mem, 0, 0, BMODE_OPAQUE, BOP_COPY, 0, (ULONG)WinSurf_BlitOptions::CopyAlpha)`, then `mem.CreateMask`. Surfaces made with `Create` are released with `Delete()` before `delete`.
- `CreateMask(nullptr, 0)` returns the size; the 44-byte `sMask` header (`mkWidth`, `mkHeight`, `mkWidthBytes`, ...) is followed by rows of `mkWidthBytes` bytes. **The bit order is not documented: measure it.** Draw two dots on a small memory surface (`Fill` with the transparent colour, `SetPixel`), take its mask, and see which bits are set. On the tested machine the leftmost pixel was the lowest bit; our first guess (high bit of a 16-bit word) split shapes into strips.
- A mask under about 1% opaque is a failed read: fall back to the bounding box rather than casting nothing.

## Backdrops (Lumen)

- Fusion's background collision mask is reachable through `rhPtr->rh4.rh4ColMaskTestRect(hoPtr, x, y, w, h, layer, plane)`: frame pixels, layer -1 = all, plane 0 = obstacles, 1 = platforms.
- **It returned TRUE for free space** on the tested machine, the opposite of what we assumed. Rectangle answers are monotonic, which tells the meanings apart: test the whole window and points inside it. A window that answers FALSE with points that answer TRUE means "TRUE = free".
- Without the frame's "Total collision mask" option (`LEF_TOTALCOLMASK` in `rhFrame->hdr.Flags`) Fusion keeps the mask only around the window: read only what is inside the window, and more as it scrolls. A quadtree per tile keeps the test count low (920 tiles in about 20,000 tests).

## Getting pixels to the screen fast (Lumen, measured in Fusion with Direct3D 11)

- **`CreateFromFilePath` costs a large fixed amount per texture**: about 4 ms for a 130x130 tile, about 7 ms for 642x362, about 4.5 ms for 322x182. Splitting a picture into texture tiles made things worse (9 tiles: 36 ms). One texture per update, cut to the visible part, is the best the PNG route can do.
- **Faster: write a memory surface and blit it into a texture.** A raw memory surface (as above, plus `CreateAlpha()`), written through `LockBuffer()`/`UnlockBuffer()` and `LockAlpha()`/`UnlockAlpha()`, then `mem.Blit(*tex->surf)` into a texture made with `DarkEdif::Surface(rhPtr, false, false, w, h, true)`: about 1.2 ms per update instead of about 8.6 ms. Fusion **refused** (returned FALSE) the source-rectangle `Blit` and the `Blit` with `CopyAlpha` into the texture; the plain whole-surface `Blit(dest)` was accepted.
- Measure the memory layout before writing into it: write a few bytes at the start of the colour buffer and read them back with `GetPixel` at the top and bottom row (row order, channel order); find one written row of alpha through the surface's collision mask. On the tested machine both were top-down, 24-bit, blue byte first. Index rows from the buffer start with the absolute pitch; `GetPitch()` can be negative.
- Keep a guarded fallback chain for drawing methods: write "tried N" to a small file in `%TEMP%` before first use and "ok N" after the first complete draw, so a method that crashes is skipped at the next launch; write the reason when a method fails without crashing, and show it in a debug expression (a confirmed method is preferred later, so a reason shown only in the first run is lost). Tie the file to the build (`__DATE__ __TIME__`) so a new build tries again.
- CPU work: split per-pixel loops over worker threads (a radius-500 light went from 6 ms to 1.6 ms on 8 threads). Own the threads in the extension object and join them in its destructor: joining threads from static destructors during DLL unload can hang Windows (loader lock).
- When an update is still expensive, skip a few frames of calculation and upload after it rather than dropping the frame rate, but only while the last upload still covers the window.

## Debugging an extension you cannot run (additions)

- A text expression with counters and timings (`DebugInformation$`) located every Lumen problem in one round trip: method chosen and why, per-step timings (encode, write, load), shape-reading source, measured layouts, backdrop scan state, Handle/Display counts.
- Write a breadcrumb log to `%TEMP%`, and copy the previous run's log aside at startup: the user restarts after a crash, and the log that shows the crash is otherwise overwritten.
- Make the mock reproduce what Fusion actually did (the near-empty texture mask, "TRUE = free", refused blits) as soon as a test reveals it, so the fix is tested against the real behaviour.

## Pitfall checklist (additions from Lumen)

| Mistake | What happened | Rule |
| --- | --- | --- |
| Trusted `CreateFromImageBankID` + `GetCollisionMask` | Shapes lost transparency, then came out as stripes | Lock the bank image, copy to your own memory surface, read `sMask` fields yourself |
| Guessed the mask bit order | Shapes split into 8 px strips | Measure it with a probe surface |
| Assumed `rh4ColMaskTestRect` returns TRUE on collision | Almost all empty space became solid | Detect the meaning from monotonic answers |
| Default value changed around an object action | Second instance got the wrong value | Values for object actions are parameters |
| Static frame surface from `CreateFromMainWindow` | Nothing drawn after a frame restart | Fetch `WinGetSurface` per draw |
| Texture tiles to save upload time | 4x slower | Fusion's cost is per texture: send one |
| Source-rectangle blit into a texture | Refused | Blit the whole memory surface |
| Combo-box property read as a number | Fatal error | Read combo boxes as text |

## Standard (software) display mode keeps the old picture

In Standard mode Fusion redraws only the zones that changed (around moving objects) and keeps the rest of the window from the last frame. An object that darkens the whole window on every draw then darkens it again on top of the last frame: the screen goes black within a second, moving objects get lighter boxes around them (their zones were redrawn), and stripes appear where parts were copied to the screen. DarkEdif's `Surface::WasAltered` does nothing for this (its zone calls are commented out). Lumen calls `Runtime.Redisplay()` (RFUNCTION REDISPLAY) in that mode on every frame where its picture changes, so it always draws on a freshly redrawn frame. On frames with no change it asks for nothing and Fusion keeps the finished frame; if Fusion calls the display routine on such a frame anyway, Lumen switches to a full redraw every frame (DebugInformation: "display standard (full redraws N, every frame)"). A full redraw plus blending a window-sized overlay in software costs several milliseconds, which is the price of Standard mode. Direct3D modes redraw everything every frame anyway.

Measured later: Fusion calls the display routine of a full-window manual-display object on every frame in Standard mode, even when nothing changed and even without asking for a redraw, with no clip rectangle (GetClipRect gives the whole window). So "redraw only on changes" cannot work. Lumen now draws differently in that mode: it locks the frame surface (LockBuffer; row order and channel order measured against GetPixel) and blends the lightmap in itself, keeping a copy of the scene without Lumen. A frame pixel that still equals what Lumen wrote last frame was not redrawn by Fusion; anything else is new scene. Scrolling shifts the copies by the camera movement. No full redraw needed. "Debug: Standard mode drawing" switches back to Fusion's blit plus a full redraw every frame.

## SurfaceDriver is not in version order

`SurfaceDriver` runs DIB, WinGDI, DirectDraw, Bitmap, 3DFX, Direct3D9, Direct3D8, Direct3D11. A test like "driver < Direct3D8" (DarkEdif's `WasAltered` uses it for "software display mode") is also true in Direct3D 9. Software modes are the ones below Direct3D9.

## Files on the player's disk

Writing to the temp folder from a runtime extension should be opt-out and say where it writes. Lumen's PNG texture method (encode the lightmap as a PNG, write it to %TEMP%, load it with `CreateFromFilePath`) was removed: it rewrote a file whenever the lighting changed, which is pointless SSD wear, and the direct method (memory surface + blit into a texture) covers every display mode. What remains is behind two Performance checkboxes: "Fall back after a crash" (`Lumen-method-<game>.txt`, the crash guard for drawing methods and shape reading, compacted at every start) and "Write log files" (`Lumen-debug-<game>.log`). `<game>` comes from `Runtime.GetApplicationName`, so games do not share a crash memory. A normal shutdown (the object's destructor) writes "clean" for anything tried but not yet confirmed, so closing the game early does not look like a crash.


## Measuring what an extension costs the machine

Lumen reports, per second, its processor time per frame, bytes sent to the graphics card (every `UpdateSubresource`, and whole-surface blits into textures), graphics memory held, and bytes written to disk, and puts a WARNING at the front of DebugInformation when one of them is beyond what it should ever be. Two lessons from doing this: the graphics card's own time needs timestamp queries (`D3D11_QUERY_TIMESTAMP_DISJOINT` + two `TIMESTAMP`s), read a few frames later with `D3D11_ASYNC_GETDATA_DONOTFLUSH` so nothing waits; and the time that looked like "GPU cost" was almost all processor-side work around the pass (preparing data, uploads). With 90 moving lights the processor's shadow rays (6 ms per update) were the real cost, so the rays moved to the graphics card: a ray pass draws one instance per light whose rays changed into an R32_FLOAT render target, walking an R16_UINT obstacle map of the whole frame (one bit per Lumen layer, one for backdrops) that is patched only where obstacles changed. The processor keeps no copy of that map: its cells are filled from the wall grids as they are sent (a whole map in bands of about 4 MB), which saved a copy as large as the wall grids.

Fusion does not tell extensions when backdrops are added or removed at run time. Lumen re-reads the tiles it has already read that some light reaches, in turn, paced to go round them about twice a second (the tile count of the last sweep sets the pace; fractions carry over) and capped at 0.25 ms per frame, and patches only tiles that differ. Without the pacing the re-check spent the whole cap every frame even in a still scene; DebugInformation reports the measured cost of one `rh4ColMaskTestRect` call.

## Calling another extension's collision mask

Fusion keeps a table of every extension's entry points, `rh4.rh4KpxJumps` (struct `kpj`), indexed by `hoType - KPX_BASE` (32). Its `GetRunObjectCollisionMask(HeaderObject*, flags)` is what Fusion calls in collision tests, so any extension can ask another object for its mask the same way. The table's layout is not reliably documented: DarkEdif's `kpj` struct and the `KPJ_` offset constants (from MMF1) disagree, and a lookup by `sizeof(kpj)` found nothing in the first Fusion test. Lumen therefore assumes no layout: it searches the table memory (only readable pages, `VirtualQuery`) for its own exported `HandleRunObject`, and for other words that are some loaded DLL's exported `HandleRunObject` (`GetModuleHandleEx(FROM_ADDRESS)` + `GetProcAddress`). The entry at the right distance for the object's `hoType` gives the extension's DLL, and that DLL's exported `GetRunObjectCollisionMask` is called directly. The mask is an `sMask` header followed by rows of `mkWidthBytes`, the same format and bit order as Fusion's own masks, placed at the object's `hoX - hoImgXSpot`, `hoY - hoImgYSpot`.

## Wall grid memory

Lumen's wall grids hold one byte per cell (an overlap count, saturating at 255) per Lumen layer with walls, plus a 16-bit copy for the graphics card (one bit per layer). With two bytes per cell a 10,240 x 6,000 frame could not get 2 px cells within 64 MB, and the coarser 3 px cells showed as gaps where slopes meet walls (a half-solid cell sticking out past the wall). Known limitation, documented at ObstacleGrid::Count: more than 255 overlapping obstacles on one cell of one layer saturate the count.
