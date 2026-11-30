#!/usr/bin/env python3
"""Lumen: single source of truth for the extension's actions, conditions and expressions.

Generates, from the SPEC below:
  DarkExt.json        built on top of the DarkEdif template's own DarkExt.json, so any field this
                      script does not know about is inherited from the template's example entries
  LumenMembers.inc    member declarations, #included inside `class Extension`
  LumenCtor.inc       LinkAction/LinkCondition/LinkExpression calls + init, #included in the constructor
  docs/API.md         human readable reference

Usage:
  gen_ext_json.py --template <template DarkExt.json> --out <project dir> [--docs <API.md>]
  gen_ext_json.py --selfcheck        (offline: consistency checks against LumenExt.cpp)
"""
import argparse, copy, json, os, re, sys

IDENT = "LUMN"          # four characters, unique. Never change after release.
NAME = "Lumen"
AUTHOR = "Lumen contributors"
COMMENT = "Fast 2D lighting with shadows: ambient darkness, many lights, obstacle and object shadows."

I, F, T, O = "Integer", "Float", "Text", "Object"
CTYPE = {I: "int", F: "float", T: "const TCHAR*", O: "RunObject*"}

from collections import namedtuple
# Action:     fn, menu label, event-editor sentence (%0, %1... = parameters), parameters, menu group
# Condition:  fn, menu label, sentence ("%o :" = the object's name), parameters, is trigger, menu group
# Expression: fn, menu label, name typed in expressions (ends with "(" ; "$(" for text), return type, parameters, group
# IDs are list positions: only ever append once released.
Act = namedtuple("Act", "fn label title params group")
Cond = namedtuple("Cond", "fn label title params trigger group")
Exp = namedtuple("Exp", "fn label title ret params group")

ACTIONS = [
 Act("SetAmbient", "Set ambient brightness", "Set ambient brightness to %0 (0 = pitch black, 100 = no darkness)",
     [(F, "Ambient brightness (0 to 100)")], "Ambient light"),
 Act("CreateLight", "Create light at position", "Create light %0 at X=%1, Y=%2 (radius %3, brightness %4, Lumen layer %5)",
     [(I, "Light ID (-1 = pick one automatically)"), (F, "X position"), (F, "Y position"), (F, "Radius in pixels"),
      (F, "Brightness (0 to 100)"), (I, "Lumen layer (lights and objects on the same Lumen layer cast shadows)")], "Lights"),
 Act("DeleteLight", "Delete light", "Delete light %0", [(I, "Light ID")], "Lights"),
 Act("DeleteAllLights", "Delete all lights", "Delete all lights", [], "Lights"),
 Act("SetLightPosition", "Set light position", "Set position of light %0 to X=%1, Y=%2", [(I, "Light ID"), (F, "X position"), (F, "Y position")], "Lights"),
 Act("SetLightRadius", "Set light radius", "Set radius of light %0 to %1 pixels", [(I, "Light ID"), (F, "Radius in pixels")], "Lights"),
 Act("SetLightBrightness", "Set light brightness", "Set brightness of light %0 to %1 (0 to 100)", [(I, "Light ID"), (F, "Brightness (0 to 100)")], "Lights"),
 Act("SetLightFalloff", "Set light fade from center (falloff)", "Set fade from center of light %0 to %1 (1 = even, 2 = smooth, higher = tighter core)",
     [(I, "Light ID"), (F, "Falloff (1 = even, 2 = smooth, higher = tighter core)")], "Lights"),
 Act("SetLightEnabled", "Enable / disable light", "Turn light %0 on or off: %1 (1 = on, 0 = off)", [(I, "Light ID"), (I, "On (1) or off (0)")], "Lights"),
 Act("CreateLightOnObject", "Create and attach light at object",
     "Create light %0 on %1 and attach it (radius %2, brightness %3, Lumen layer %4, offset X=%5, Y=%6)",
     [(I, "Light ID (-1 = pick one automatically)"), (O, "Object to attach the light to"), (F, "Radius in pixels"),
      (F, "Brightness (0 to 100)"), (I, "Lumen layer (lights and objects on the same Lumen layer cast shadows)"), (F, "Offset X"), (F, "Offset Y")], "Lights"),
 Act("AttachLightToObject", "Attach light to object", "Attach light %0 to %1 (offset X=%2, Y=%3)",
     [(I, "Light ID"), (O, "Object to follow"), (F, "Offset X"), (F, "Offset Y")], "Lights"),
 Act("DetachLight", "Detach light from object", "Detach light %0 from its object", [(I, "Light ID")], "Lights"),
 Act("AddObstacleRect", "Add shadow at custom rectangle", "Add shadow rectangle at X=%0, Y=%1, size %2 x %3 on Lumen layer %4",
     [(I, "X position"), (I, "Y position"), (I, "Width"), (I, "Height"), (I, "Lumen layer (lights and objects on the same Lumen layer cast shadows)")], "Shadows"),
 Act("ClearObstacles", "Remove shadows at custom rectangles on a Lumen layer", "Remove all shadow rectangles on Lumen layer %0",
     [(I, "Lumen layer")], "Shadows"),
 Act("AddShadowCasterObject", "Add shadow at active object", "Make %0 cast shadows on Lumen layer %1",
     [(O, "Object that casts shadows"), (I, "Lumen layer (lights and objects on the same Lumen layer cast shadows)")], "Shadows"),
 Act("RemoveShadowCasterObject", "Remove shadow at active object", "Stop %0 casting shadows", [(O, "Object")], "Shadows"),
 Act("SetQuality", "Set lightmap pixel size", "Set lightmap pixel size to %0 (1 = sharpest, 2 = balanced, 4 or more = faster and softer)", [(I, "Pixel size (1 to 16)")], "Performance"),
 Act("SetRenderOptions", "Debug: render options",
     "Debug: method %0 (-1 auto, 0-2, 4-5), shade levels %1, invert blend %2, transparent %3, copy-alpha %4, smooth %5 (-1 = default, 0 = off, 1 = on)",
     [(I, "Method (-1 = automatic, 0 = alpha lock, 1 = alpha surface, 2 = rectangles, 4 = direct, 5 = GPU)"),
      (I, "Shade levels (4 to 64; rectangles method)"),
      (I, "Invert blend direction (1/0, rectangles method)"),
      (I, "Transparent flag of the blit (-1 = method default, 0, 1)"),
      (I, "Copy-alpha blit flag (-1 = method default, 0, 1)"),
      (I, "Anti-alias (smooth) blit flag (-1 = method default, 0, 1)")], "Light debug"),
 Act("ShowBlendTest", "Debug: show blend test pattern", "Debug: show blend test pattern %0 (1 = on, 0 = off)",
     [(I, "On (1) or off (0)")], "Light debug"),
 Act("SetShadowShape", "Set shadow shape", "Set shadow shape to %0 (1 = follow the image's transparency, 0 = bounding box)",
     [(I, "Shape (1 = image transparency, 0 = bounding box)")], "Shadows"),
 Act("DebugShadowMask", "Debug: shadow mask bit layout", "Debug: shadow mask bit layout %0 (0 = measure, 1 = low bit first, 2 = high bit of 16-bit word, 3 = high bit of byte), invert %1 (1/0)",
     [(I, "Layout (0 = measure, 1 = low bit first, 2 = high bit of 16-bit word, 3 = high bit of byte)"), (I, "Invert (1/0, ignored when measuring)")], "Light debug"),
 Act("SetBackdropShadows", "Backdrop shadow options (layers, platforms)",
     "Backdrop shadows %0 (1 = on, 0 = off) from Fusion layer %1 (0 = all), blocking lights on Lumen layer %2 (-1 = all), platforms too %3 (1/0)",
     [(I, "On (1) or off (0)"), (I, "Fusion layer the backdrops are on (0 = all Fusion layers)"),
      (I, "Lumen layer whose lights they block (-1 = all Lumen layers)"), (I, "Platform backdrops cast shadows too (1/0)")], "Shadows"),
 Act("RescanBackdrops", "Update shadows on backdrops", "Update shadows on backdrops (after adding or removing backdrops)", [], "Shadows"),
 # Retired: kept so the IDs of the actions after them stay the same (Fusion stores actions by ID in existing events).
 # Not in the menu; they do nothing.
 Act("RetiredTextureTiles", "(removed) texture tile size", "(removed) texture tile size %0", [(I, "Ignored")], "Light debug"),
 Act("RetiredTextureFormat", "(removed) texture format", "(removed) texture format %0", [(I, "Ignored")], "Light debug"),
 Act("SetMaxTextureUpdates", "Set maximum lightmap updates per second", "Set maximum lightmap updates to %0 per second (0 = no limit)",
     [(I, "Updates per second (0 = no limit)")], "Performance"),
 Act("DebugShadowSource", "Debug: shadow shape source", "Debug: read shadow shapes from %0 (0 = copy + collision mask, 1 = copy + alpha plane, 2 = image bank's own mask)",
     [(I, "Source (0 = copy + collision mask, 1 = copy + alpha plane, 2 = image bank's own mask)")], "Light debug"),
 Act("DebugBackdropMeaning", "Debug: backdrop test meaning", "Debug: Fusion's backdrop test answers TRUE for %0 (0 = detect, 1 = obstacle, 2 = free space)",
     [(I, "Meaning (0 = detect, 1 = obstacle, 2 = free space)")], "Light debug"),
 Act("SetAmbientColor", "Set ambient color", "Set ambient (darkness) color to R=%0, G=%1, B=%2",
     [(I, "Red (0 to 255)"), (I, "Green (0 to 255)"), (I, "Blue (0 to 255)")], "Ambient light"),
 Act("SetLightColor", "Set light color", "Set color of light %0 to R=%1, G=%2, B=%3 (white = no tint)",
     [(I, "Light ID"), (I, "Red (0 to 255)"), (I, "Green (0 to 255)"), (I, "Blue (0 to 255)")], "Lights"),
 Act("RemoveObstacleRect", "Remove shadow at custom rectangle", "Remove shadow rectangle at X=%0, Y=%1, size %2 x %3",
     [(I, "X position"), (I, "Y position"), (I, "Width"), (I, "Height")], "Shadows"),
 Act("RemoveAllShadowCasterObjects", "Remove shadows at all active objects", "Stop all objects casting shadows", [], "Shadows"),
 Act("ClearAllObstacles", "Remove shadows at all custom rectangles", "Remove all shadow rectangles (every shadow layer)", [], "Shadows"),
 Act("SetBackdropShadowsOn", "Set shadows on backdrops on/off", "Set shadows on backdrops %0 (1 = on, 0 = off)", [(I, "On (1) or off (0)")], "Shadows"),
 Act("SetLightShadowLayer", "Set light Lumen layer", "Set Lumen layer of light %0 to %1", [(I, "Light ID"), (I, "Lumen layer")], "Lights"),
 Act("SetDefaultLightColor", "Set default light color", "Set default color of new lights to R=%0, G=%1, B=%2 (white = no tint)",
     [(I, "Red (0 to 255)"), (I, "Green (0 to 255)"), (I, "Blue (0 to 255)")], "Lights"),
 Act("SetDefaultFalloff", "Set default fade from center", "Set default fade from center of new lights to %0 (1 = even, 2 = smooth, higher = tighter core)",
     [(F, "Fade from center (1 = even, 2 = smooth, higher = tighter core)")], "Lights"),
 Act("SetDefaultEdge", "Set default depth into walls", "Set default depth into walls of new lights to %0 pixels",
     [(F, "How many pixels deep a light reaches into walls (0 = none)")], "Lights"),
 Act("SetLightEdge", "Set light depth into walls", "Set depth into walls of light %0 to %1 pixels", [(I, "Light ID"), (F, "How many pixels deep a light reaches into walls (0 = none)")], "Lights"),
 Act("SetObjectShadowLayer", "Set Lumen layer of active object", "Set Lumen layer of %0 to %1 (it casts shadows from now on)",
     [(O, "Object"), (I, "Lumen layer")], "Shadows"),
 Act("SetColoredLights", "Set colored lights on/off", "Set colored lights %0 (1 = on, 0 = off: lights are white, which is faster)",
     [(I, "On (1) or off (0)")], "Performance"),
 Act("SetFrameSkipping", "Set light calculation frame skipping",
     "Let the lighting skip up to %0 frames after an expensive update (0 = never skip)",
     [(I, "Most frames to skip (0 = never, 3 = default; higher = smoother frame rate, lights trail more)")], "Performance"),
 Act("DebugGpuPremultiply", "Debug: GPU premultiplied alpha", "Debug: GPU method writes premultiplied colour %0 (1/0)",
     [(I, "Premultiplied (1) or not (0)")], "Light debug"),
 Act("DebugStandardDrawing", "Debug: Standard mode drawing", "Debug: Standard display mode drawing %0 (0 = Fusion blits with a full redraw every frame, 1 = experimental: Lumen blends into the frame)",
     [(I, "0 = Fusion blit with a full redraw every frame (default), 1 = experimental: Lumen blends into the frame (faster, shows glitches)")], "Light debug"),
 Act("SetCrashFallback", "Set fall back after a crash", "Set fall back after a crash %0 (1 = on, 0 = off)",
     [(I, "On (1) or off (0)")], "Performance"),
 Act("SetLogFiles", "Set write log files", "Set write log files %0 (1 = on, 0 = off)",
     [(I, "On (1) or off (0)")], "Performance"),
 Act("SetMaxRays", "Set shadow rays per light", "Set shadow rays per light to %0 at most (32 to 4096, 1024 = default)",
     [(I, "Most rays per light (32 to 4096)")], "Performance"),
 Act("DebugGpuRays", "Debug: GPU ray casting", "Debug: graphics card casts the shadow rays %0 (1 = yes, default; 0 = the processor casts them)",
     [(I, "On (1) or off (0)")], "Light debug"),
 Act("SetLightShapeCircle", "Circle", "Set light %0 to a circle of radius %1", [(I, "Light ID"), (F, "Radius in pixels")], "Lights"),
 Act("SetLightShapeEllipse", "Ellipse", "Set light %0 to an ellipse of X radius %1, Y radius %2",
     [(I, "Light ID"), (F, "X radius in pixels"), (F, "Y radius in pixels")], "Lights"),
 Act("SetLightShapeRectangle", "Rectangle", "Set light %0 to a rectangle of X radius %1, Y radius %2 (half its width and height)",
     [(I, "Light ID"), (F, "X radius in pixels (half the width)"), (F, "Y radius in pixels (half the height)")], "Lights"),
 Act("SetLightShapeCone", "Cone", "Set light %0 to a cone reaching %1 pixels, %2 degrees wide",
     [(I, "Light ID"), (F, "Reach in pixels"), (F, "Width in degrees (1 to 360)")], "Lights"),
 Act("SetLightRotation", "Set light rotation", "Set rotation of light %0 to %1 degrees (0 = right, counter-clockwise)",
     [(I, "Light ID"), (F, "Rotation in degrees (0 = right, 90 = up)")], "Lights"),
 Act("SetLightSoftness", "Set light softness", "Set softness of light %0 to %1 pixels (fades its outline: cone sides, rectangle corners; 0 = hard)",
     [(I, "Light ID"), (F, "Softness in pixels (0 = hard outline)")], "Lights"),
 Act("SetLightMaskAnimation", "Play object's animation", "Light %0: mask plays animation %2, direction %3 of %1 at %4 frames per second, loop %5, from frame %6 (-1 = random)",
     [(I, "Light ID"), (O, "Active object holding the frames"), (I, "Animation number (0 = Stopped, 1 = Walking, ...)"), (I, "Direction (0 to 31)"),
      (F, "Frames per second"), (I, "Loop (1 = yes, 0 = no)"), (I, "Start frame (-1 = random, so lights do not move in step)")], "Lights"),
 Act("SetLightMaskImage", "Use object's image", "Light %0: mask is the image of %1 (follow its animation: %2)",
     [(I, "Light ID"), (O, "Active object"), (I, "Follow its animation (1 = follow, 0 = take the current image once)")], "Lights"),
 Act("SetLightProjectionAnimation", "Play object's animation", "Light %0: projection plays animation %2, direction %3 of %1 at %4 frames per second, loop %5, from frame %6 (-1 = random)",
     [(I, "Light ID"), (O, "Active object holding the frames"), (I, "Animation number (0 = Stopped, 1 = Walking, ...)"), (I, "Direction (0 to 31)"),
      (F, "Frames per second"), (I, "Loop (1 = yes, 0 = no)"), (I, "Start frame (-1 = random, so lights do not move in step)")], "Lights"),
 Act("SetLightProjectionImage", "Use object's image", "Light %0: projection is the image of %1 (follow its animation: %2)",
     [(I, "Light ID"), (O, "Active object"), (I, "Follow its animation (1 = follow, 0 = take the current image once)")], "Lights"),
 Act("RemoveLightMask", "Remove light mask", "Remove the mask of light %0", [(I, "Light ID")], "Lights"),
 Act("RemoveLightProjection", "Remove light projection", "Remove the projection of light %0", [(I, "Light ID")], "Lights"),
 Act("SetShadowPrecision", "Set shadow precision", "Set shadow precision to %0 pixels (smaller = finer; walls are read again)",
     [(I, "Precision in pixels (1 = pixel by pixel, 2 = balanced, up to 16)")], "Performance"),
]

# Not in the menu: the retired ones, and "Set light radius" (replaced by Set light shape and size > Circle; still works in
# existing events).
RETIRED_ACTIONS = {"RetiredTextureTiles", "RetiredTextureFormat", "SetLightRadius"}
HEADER_ID_FN = "RetiredTextureTiles"   # menu category lines like "(Brightness and color)": greyed items, using a do-nothing action

# The action menu, in the order it appears in Fusion. Names are action functions; "---" is a separator line, which
# keeps Lumen's actions apart from Fusion's own entries above and below them.
ACTION_MENU = [
 "---",
 ("Ambient light", ["SetAmbient", "SetAmbientColor"]),
 ("Lights", [
   ("Create lights", ["CreateLight", "CreateLightOnObject"]),
   ("Delete lights", ["DeleteLight", "DeleteAllLights"]),
   ("Update light", [
     "(Shape and position)",                     # no separator first: DarkEdif needs an item first to see a submenu
     ("Set light shape and size", ["SetLightShapeCircle", "SetLightShapeEllipse", "SetLightShapeRectangle", "SetLightShapeCone"]),
     "SetLightPosition", "SetLightRotation",
     "---", "(Brightness and color)",
     "SetLightBrightness", "SetLightColor", "SetLightFalloff", "SetLightSoftness", "SetLightEnabled",
     "---", "(Light images)",
     ("Set light mask", ["SetLightMaskAnimation", "SetLightMaskImage"]),
     ("Set light projection", ["SetLightProjectionAnimation", "SetLightProjectionImage"]),
     "RemoveLightMask", "RemoveLightProjection",
     "---", "(Walls and shadows)",
     "SetLightEdge", "SetLightShadowLayer",
   ]),
   ("Light settings", ["SetDefaultLightColor", "SetDefaultFalloff", "SetDefaultEdge", "AttachLightToObject", "DetachLight"]),
 ]),
 ("Shadows", [
   ("Set shadow casting", [
     ("Backdrops", ["SetBackdropShadowsOn", "RescanBackdrops", "SetBackdropShadows"]),
     ("Active objects", ["AddShadowCasterObject", "AddObstacleRect"]),
   ]),
   ("Remove shadow casting", ["RemoveShadowCasterObject", "RemoveObstacleRect", "RemoveAllShadowCasterObjects", "ClearAllObstacles", "ClearObstacles"]),
   ("Shadow settings", ["SetShadowShape", "SetObjectShadowLayer"]),
 ]),
 ("Performance", ["SetQuality", "SetMaxRays", "SetShadowPrecision", "SetColoredLights", "SetFrameSkipping", "SetMaxTextureUpdates", "---", "SetCrashFallback", "SetLogFiles"]),
 ("Light debug", ["SetRenderOptions", "ShowBlendTest", "DebugShadowMask", "DebugShadowSource", "DebugBackdropMeaning", "DebugGpuPremultiply", "DebugGpuRays", "DebugStandardDrawing"]),
 "---",
]

CONDITIONS = [
 Cond("OnLightCreated", "On light created", "%o : On light created", [], True, "Lights"),
 Cond("LightExists", "Light exists", "%o : Light %0 exists", [(I, "Light ID")], False, "Lights"),
]

EXPRESSIONS = [
 Exp("LightCount", "Number of lights", "NumberOfLights(", I, [], "Lights"),
 Exp("LastLightID", "ID of the last created light", "LastCreatedLightID(", I, [], "Lights"),
 Exp("LightX", "X position", "LightX(", F, [(I, "Light ID")], "Lights"),
 Exp("LightY", "Y position", "LightY(", F, [(I, "Light ID")], "Lights"),
 Exp("LightRadius", "Radius (reach)", "LightRadius(", F, [(I, "Light ID")], "Lights"),
 Exp("LightBrightness", "Brightness (0 to 100)", "LightBrightness(", F, [(I, "Light ID")], "Lights"),
 Exp("Ambient", "Ambient brightness (0 to 100)", "AmbientLevel(", F, [], "Ambient light"),
 Exp("DebugInfo", "Debug information", "DebugInfo$(", T, [], "Light debug"),
 Exp("LastError", "Last error message", "LastError$(", T, [], "Light debug"),
 Exp("AmbientColor", "Ambient color (Fusion color value)", "AmbientColor(", I, [], "Ambient light"),
 Exp("LightColor", "Color (Fusion color value)", "LightColor(", I, [(I, "Light ID")], "Lights"),
 Exp("RenderMethod", "Render method", "RenderMethod$(", T, [], "Performance"),
 Exp("LightsOnScreen", "Number of lights on screen", "NumberOfLightsOnScreen(", I, [], "Lights"),
 Exp("LightShape", "Shape (circle, ellipse, rectangle, cone)", "LightShape$(", T, [(I, "Light ID")], "Lights"),
 Exp("LightRotation", "Rotation (degrees)", "LightRotation(", F, [(I, "Light ID")], "Lights"),
 Exp("LightRadiusX", "X radius", "LightRadiusX(", F, [(I, "Light ID")], "Lights"),
 Exp("LightRadiusY", "Y radius", "LightRadiusY(", F, [(I, "Light ID")], "Lights"),
 Exp("LightConeWidth", "Cone width (degrees)", "LightConeWidth(", F, [(I, "Light ID")], "Lights"),
 Exp("LightSoftness", "Softness (pixels)", "LightSoftness(", F, [(I, "Light ID")], "Lights"),
 Exp("LightMaskFrame", "Mask frame (-1 = none)", "LightMaskFrame(", I, [(I, "Light ID")], "Lights"),
 Exp("LightProjectionFrame", "Projection frame (-1 = none)", "LightProjectionFrame(", I, [(I, "Light ID")], "Lights"),
 Exp("LightFalloff", "Fade from center", "LightFadeFromCenter(", F, [(I, "Light ID")], "Lights"),
 Exp("LightEnabled", "Enabled (1 = on, 0 = off)", "LightEnabled(", I, [(I, "Light ID")], "Lights"),
 Exp("LightDepthIntoWalls", "Depth into walls (pixels)", "LightDepthIntoWalls(", F, [(I, "Light ID")], "Lights"),
 Exp("LightLumenLayer", "Lumen layer", "LightLumenLayer(", I, [(I, "Light ID")], "Lights"),
 Exp("MemoryUsage", "Memory usage", "MemoryUsage$(", T, [], "Performance"),
]

# The expression menu, laid out like the action menu ("---" separators, "(Heading)" greyed lines, (name, [...]) submenus).
EXPRESSION_MENU = [
 ("Ambient light", ["Ambient", "AmbientColor"]),
 ("Lights", [
   "LastLightID", "LightCount", "LightsOnScreen",
   "---",
   ("Light properties", [
     "(Shape and position)",
     "LightShape", "LightX", "LightY", "LightRadius", "LightRadiusX", "LightRadiusY", "LightConeWidth", "LightRotation",
     "---", "(Brightness and color)",
     "LightBrightness", "LightColor", "LightFalloff", "LightSoftness", "LightEnabled",
     "---", "(Light images)",
     "LightMaskFrame", "LightProjectionFrame",
     "---", "(Walls and shadows)",
     "LightDepthIntoWalls", "LightLumenLayer",
   ]),
 ]),
 ("Performance", ["RenderMethod", "MemoryUsage"]),
 ("Light debug", ["DebugInfo", "LastError"]),
]

# Editor properties: (kind, title, info, default, extra). Kinds: heading (Fusion's "Group" property: the blue section title
# other extensions show; "Folder" would make collapsible sections, "Text" a plain row) / checkbox / slider or spin (extra = (min, max)) / color / combo (extra = items; default = an
# item's text). Adding, removing or renaming one changes DarkEdif's property
# hash, so objects placed with an older build may have to be inserted again: change these rarely, and all at once.
PROPERTIES = [
 ("heading", "Ambient light", "Light everywhere in the frame, before any light is added", None, None),
 ("slider", "Ambient brightness (%)", "How bright the frame is with no lights. 0 = pitch black, 100 = no darkness at all", 10, (0, 100)),
 ("color", "Ambient color", "Colour of the darkness. Black for plain night, dark blue for moonlight, dark red for a cave or an alarm", 0, None),
 ("heading", "Default light", "What new lights start with. Each light can be changed afterwards (Lights > Update light)", None, None),
 ("color", "Light color", "Colour new lights tint what they light. White = no tint (plain light)", 0xFFFFFF, None),
 ("combo", "Light fade from center", "How a light fades from its centre to its edge. 1 = evenly, like a wide flat light; 2 = smooth natural glow; "
  "higher = a bright core that drops off quickly, like a candle or a spotlight",
  "2 (smooth)", ["1 (even)", "1.5", "2 (smooth)", "3 (tight)", "4 (very tight)"]),
 ("slider", "Light depth into walls (px)", "How many pixels deep a light reaches into the walls (backdrops and objects) that block it, so their "
  "side facing the light looks lit. 0 = the shadow starts right at their edge. Works in steps of the lightmap pixel size (2 px by default)", 2, (0, 32)),
 ("heading", "Shadows", "What casts shadows", None, None),
 ("checkbox", "Backdrops cast shadows", "Backdrops whose obstacle type is Obstacle or Platform block light", True, None),
 ("combo", "Shadow shape", "How objects cast shadows: the exact shape of their image, or their rectangle (slightly faster)",
  "Follow image transparency", ["Follow image transparency", "Bounding box"]),
 ("heading", "Performance", "Speed against sharpness", None, None),
 ("spin", "Lightmap pixel size", "Resolution of the lighting: one lightmap pixel covers this many screen pixels each way. 1 is the "
  "sharpest and slowest; 2 is balanced; 4 or more is faster and softer (4 has a quarter of the pixels of 2). This setting has the "
  "biggest effect on speed", 2, (1, 16)),
 ("spin", "Shadow rays per light", "Most shadow rays a light casts. Small lights cast fewer (about one per lightmap pixel around their edge), "
  "so this only matters for big lights: more rays = smoother shadow edges far from the light; fewer = faster when many lights move. "
  "1024 suits most games", 1024, (32, 4096)),
 ("spin", "Shadow precision (px)", "How finely Lumen traces walls for shadows, in pixels; smaller is finer. 1 follows walls pixel by pixel, "
  "2 is balanced. Large maps need more memory at fine settings: if it would go over about 64 MB, Lumen uses the next larger size "
  "and says so in DebugInfo", 2, (1, 16)),
 ("checkbox", "Colored lights", "Lights tint what they light in their colour. Off: every light is white, which makes updating the lighting several times cheaper when many coloured lights move", True, None),
 ("spin", "Light calculation frame skipping", "Keeps the frame rate up when the lighting is expensive to update, for example a big light moving every frame. "
  "Lumen times each lighting update; when one takes long, the lighting skips up to this many frames before the next update, so "
  "the game keeps its speed and a moving light trails a little behind its object instead. Cheap updates never skip, and still "
  "scenes are not affected. 0 = never skip: the lighting is always exact, but the frame rate may drop. Higher = smoother, "
  "with more trailing. 3 suits most games", 3, (0, 10)),
 ("checkbox", "Fall back after a crash", "If the game crashes while drawing the lights, the next start skips that render method and uses "
  "the next one (GPU, direct, rectangles). Remembered in %TEMP%\\Lumen-method-<game>.txt", True, None),
 ("checkbox", "Write log files", "Writes Lumen-debug-<game>.log to %TEMP%, showing where a crash happened. Useful while testing", True, None),
]


def load_jsonc(text):
    """Parse JSON that may contain // and /* */ comments and trailing commas (DarkEdif's DarkExt.json does)."""
    text = text.lstrip("\ufeff")
    out, i, n, in_str = [], 0, len(text), False
    while i < n:                                   # pass 1: strip comments, leave strings alone
        c = text[i]
        if in_str:
            out.append(c)
            if c == "\\" and i + 1 < n:
                out.append(text[i + 1]); i += 2; continue
            if c == '"':
                in_str = False
            i += 1; continue
        if c == '"':
            in_str = True; out.append(c); i += 1; continue
        if c == "/" and text[i + 1:i + 2] == "/":
            while i < n and text[i] not in "\r\n":
                i += 1
            continue
        if c == "/" and text[i + 1:i + 2] == "*":
            j = text.find("*/", i + 2)
            i = n if j < 0 else j + 2
            continue
        out.append(c); i += 1
    s = "".join(out)
    out, i, n, in_str = [], 0, len(s), False
    while i < n:                                   # pass 2: drop trailing commas
        c = s[i]
        if in_str:
            out.append(c)
            if c == "\\" and i + 1 < n:
                out.append(s[i + 1]); i += 2; continue
            if c == '"':
                in_str = False
            i += 1; continue
        if c == '"':
            in_str = True
        elif c == ",":
            j = i + 1
            while j < n and s[j] in " \t\r\n":
                j += 1
            if j < n and s[j] in "}]":
                i += 1; continue
        out.append(c); i += 1
    s = "".join(out)
    try:
        return json.loads(s)
    except json.JSONDecodeError as e:
        lines = s.split("\n")
        ctx = "\n".join(lines[max(0, e.lineno - 3):e.lineno + 2])
        sys.exit("Could not parse the template DarkExt.json (%s). Context after comment removal:\n%s" % (e, ctx))


def menu(entries, group_of, label_of, after=None):
    """Menu in DarkEdif format: one ["Group", [id, "Label"], ...] submenu per group, in first-seen order. `after` moves an
    entry (by function name) to just behind another one in the same group."""
    after = after or {}
    seq = list(enumerate(entries))
    for fn, prev in after.items():
        moving = [x for x in seq if x[1].fn == fn]
        if not moving: continue
        seq.remove(moving[0])
        pos = next((k for k, x in enumerate(seq) if x[1].fn == prev), len(seq) - 1)
        seq.insert(pos + 1, moving[0])
    groups, order = {}, []
    for i, e in seq:
        g = group_of(e)
        if g not in groups:
            groups[g] = []; order.append(g)
        groups[g].append([i, label_of(e)])
    return [[g] + groups[g] for g in order]


def spec_menu(spec, items, header_fn):
    """A menu spec in DarkEdif format: [id, "Label"] items, "---" separators, "(Heading)" greyed items (using the id of
    header_fn, which cannot be chosen while greyed), ["Submenu", ...] groups (nested)."""
    ids = {a.fn: i for i, a in enumerate(items)}
    def build(entries):
        out = []
        for e in entries:
            if e == "---":
                out.append("---")
            elif isinstance(e, str) and e.startswith("("):
                out.append([ids[header_fn], e, True])          # greyed: a heading, cannot be chosen
            elif isinstance(e, tuple):
                out.append([e[0]] + build(e[1]))
            else:
                out.append([ids[e], items[ids[e]].label])
        return out
    return build(spec)


def action_menu():
    """ACTION_MENU in DarkEdif format."""
    return spec_menu(ACTION_MENU, ACTIONS, HEADER_ID_FN)


def expression_menu():
    """EXPRESSION_MENU in DarkEdif format."""
    return spec_menu(EXPRESSION_MENU, EXPRESSIONS, "LightCount")


def menu_ids(menu_list):
    """Every action ID in a DarkEdif menu, walking submenus."""
    ids = []
    for e in menu_list:
        if isinstance(e, list) and e and isinstance(e[0], int):
            if not (len(e) > 2 and e[2] is True):        # greyed headings are not actions
                ids.append(e[0])
        elif isinstance(e, list) and e and isinstance(e[0], str):
            ids += menu_ids(e[1:])
    return ids


def menu_labels(menu_list):
    out = []
    for e in menu_list:
        if isinstance(e, list) and e and isinstance(e[0], int):
            out.append(e[1])
        elif isinstance(e, list) and e and isinstance(e[0], str):
            out += menu_labels(e[1:])
    return out


def clone_params(proto_params, params):
    """Build a parameter list shaped like the template's (list-of-lists or list-of-dicts)."""
    sample = proto_params[0] if proto_params else None
    out = []
    for t, n in params:
        if isinstance(sample, dict):
            keys = {k.lower(): k for k in sample}
            d = copy.deepcopy(sample)
            d[keys.get("type", "Type")] = t
            d[keys.get("name", keys.get("title", "Name"))] = n
            out.append(d)
        else:
            out.append([t, n])
    return out


def K(d, name):
    """The key in d that matches `name` ignoring case, else `name` itself."""
    for k in d:
        if isinstance(k, str) and k.lower() == name.lower():
            return k
    return name


def split_langs(tmpl):
    """Language objects of a multi-language DarkExt.json ("UK English": {...}, "French": {...}), by key."""
    return {k: v for k, v in tmpl.items() if isinstance(v, dict) and isinstance(v.get(K(v, "Actions")), list)}


def outline(tmpl):
    """Print the template's structure so a mismatch can be diagnosed from the CI log alone."""
    print("---- template DarkExt.json outline (top-level keys: %s)" % list(tmpl.keys()))
    langs = split_langs(tmpl)
    for k, v in tmpl.items():
        if k not in langs:
            print("  %s: %s" % (k, json.dumps(v)[:200]))
    if langs:
        name = "UK English" if "UK English" in langs else next(iter(langs))
        print("  language objects: %s; detail of '%s':" % (list(langs), name))
        tmpl = langs[name]
    for k, v in tmpl.items():
        if isinstance(v, dict):
            print("    %s: object %s" % (k, json.dumps(v)[:500]))
        elif isinstance(v, list):
            if k.lower().endswith("menu"):
                print("    %s: list(%d) %s" % (k, len(v), json.dumps(v)[:500]))
            else:
                print("    %s: list(%d), first=%s" % (k, len(v), json.dumps(v[0])[:500] if v else None))
        else:
            print("    %s: %s" % (k, json.dumps(v)[:100]))
    print("----")


def proto(lst):
    return copy.deepcopy(lst[0]) if lst else {}


def build_lang(tmpl):
    j = copy.deepcopy(tmpl)
    ak = K(j, "About")
    if not isinstance(j.get(ak), dict):
        j[ak] = {}
    about = j[ak]
    about[K(about, "Name")] = NAME
    for k, v in (("Author", AUTHOR), ("Comment", COMMENT)):
        if K(about, k) in about:
            about[K(about, k)] = v

    def lst(name):
        v = tmpl.get(K(tmpl, name), [])
        return v if isinstance(v, list) else []
    pa, pc, pe = proto(lst("Actions")), proto(lst("Conditions")), proto(lst("Expressions"))
    acts, conds, exprs = [], [], []
    for a_ in ACTIONS:
        a = copy.deepcopy(pa); a[K(a, "Title")] = a_.title
        a[K(a, "Parameters")] = clone_params(pa.get(K(pa, "Parameters"), []), a_.params); acts.append(a)
    for c_ in CONDITIONS:
        c = copy.deepcopy(pc); c[K(c, "Title")] = c_.title; c[K(c, "Triggered")] = c_.trigger
        c[K(c, "Parameters")] = clone_params(pc.get(K(pc, "Parameters"), []), c_.params); conds.append(c)
    for e_ in EXPRESSIONS:
        e = copy.deepcopy(pe); e[K(e, "Title")] = e_.title; e[K(e, "Returns")] = e_.ret
        e[K(e, "Parameters")] = clone_params(pe.get(K(pe, "Parameters"), []), e_.params); exprs.append(e)
    j[K(j, "Actions")], j[K(j, "Conditions")], j[K(j, "Expressions")] = acts, conds, exprs
    j[K(j, "ActionMenu")] = action_menu()
    j[K(j, "ConditionMenu")] = menu(CONDITIONS, lambda e: e.group, lambda e: e.label)
    j[K(j, "ExpressionMenu")] = expression_menu()
    tm = tmpl.get(K(tmpl, "ActionMenu"))
    # the template's menus hold [id, "Name"] items, "---" separators and ["Submenu", [id, "Name"], ...] groups
    if tm and not any(isinstance(e, list) and e and isinstance(e[0], (int, str)) for e in tm):
        print("WARNING: template menu entries look different from what this script writes: %s" % json.dumps(tm[0])[:300], file=sys.stderr)

    # Properties: clone the template's own entry of the same type where it has one (so unknown required fields are
    # inherited); the other types are written from DarkEdif's own JSON reader (DarkEdif.cpp): "Edit slider" with
    # Minimum/Maximum and an integer DefaultState, "Color" with an integer DefaultState, "Combo Box" with Items and the
    # default item's text, "Folder" with a title, "FolderEnd" with nothing.
    tprops = lst("Properties")
    TYPE = {"heading": "Group", "checkbox": "Checkbox", "slider": "Edit slider", "spin": "Edit spin",
            "color": "Color", "combo": "Combo Box"}
    def find(kind):
        for p in tprops:
            if isinstance(p, dict) and str(p.get(K(p, "Type"), "")).lower() == TYPE[kind].lower():
                return copy.deepcopy(p)
        return {"Type": TYPE[kind]}
    props = []
    for kind, title, info, default, extra in PROPERTIES:
        p = find(kind)
        for k in list(p.keys()):                         # keep only the fields this script controls (and Type)
            if k.lower() not in ("type",):
                p.pop(k)
        p["Title"] = title
        p["Info"] = info
        if kind in ("checkbox", "slider", "spin", "color", "combo"):
            p["DefaultState"] = default
        if kind in ("slider", "spin"):
            p["Minimum"], p["Maximum"] = extra
        if kind == "combo":
            p["Items"] = list(extra)
        props.append(p)
    j[K(j, "Properties")] = props
    return j


def build_json(tmpl):
    langs = split_langs(tmpl)
    if not langs:                                   # flat, single-language schema
        out = build_lang(tmpl)
        out[K(out, "Identifier")] = IDENT
        return out
    out = {k: copy.deepcopy(v) for k, v in tmpl.items() if k not in langs}
    out[K(out, "Identifier")] = IDENT
    base = "UK English" if "UK English" in langs else next(iter(langs))
    out[base] = build_lang(langs[base])             # other languages are dropped: their text would not match
    return out


def lang_of(root):
    langs = split_langs(root)
    return root[("UK English" if "UK English" in langs else next(iter(langs)))] if langs else root


def decl(ret, fn, params):
    args = ", ".join("%s p%d" % (CTYPE[t], i) for i, (t, _n) in enumerate(params))
    return "%s %s(%s);" % (ret, fn, args)


def members_inc():
    L = ["// Generated by gen_ext_json.py. Included inside `class Extension`. Do not edit."]
    L += ["std::unique_ptr<LumenState> lx;",
          "void LumenInit(float ambientPercent, int ambientColor, int lightColor, const std::wstring& lightFade, float edgeLighting,",
          "               bool backdropObstacles, const std::wstring& shadowShape,",
          "               float pixelSize, float maxRays, float shadowPrecision, bool coloredLights, float frameSkipping, bool crashFallback, bool logFiles,",
          "               int objW, int objH);",
          "REFLAG LumenHandle();", "REFLAG LumenDisplay();", ""]
    L += ["// Actions"] + [decl("void", a.fn, a.params) for a in ACTIONS]
    L += ["// Conditions"] + [decl("bool", c.fn, c.params) for c in CONDITIONS]
    L += ["// Expressions"] + [decl({I: "int", F: "float", T: "const TCHAR*"}[e.ret], e.fn, e.params) for e in EXPRESSIONS]
    return "\n".join(L) + "\n"


def ctor_inc():
    L = ["// Generated by gen_ext_json.py. Included inside the Extension constructor. Do not edit."]
    L += ["LinkAction(%d, %s);" % (i, a.fn) for i, a in enumerate(ACTIONS)]
    L += ["LinkCondition(%d, %s);" % (i, c.fn) for i, c in enumerate(CONDITIONS)]
    L += ["LinkExpression(%d, %s);" % (i, e.fn) for i, e in enumerate(EXPRESSIONS)]
    L += ["LumenInit(edPtr->Props.GetPropertyNum(std::string_view(\"Ambient brightness (%)\")),",
          "          (int)edPtr->Props.GetPropertyNum(std::string_view(\"Ambient color\")),",
          "          (int)edPtr->Props.GetPropertyNum(std::string_view(\"Light color\")),",
          "          std::wstring(edPtr->Props.GetPropertyStr(std::string_view(\"Light fade from center\"))),",
          "          edPtr->Props.GetPropertyNum(std::string_view(\"Light depth into walls (px)\")),",
          "          edPtr->Props.IsPropChecked(std::string_view(\"Backdrops cast shadows\")),",
          "          std::wstring(edPtr->Props.GetPropertyStr(std::string_view(\"Shadow shape\"))),",
          "          edPtr->Props.GetPropertyNum(std::string_view(\"Lightmap pixel size\")),",
          "          edPtr->Props.GetPropertyNum(std::string_view(\"Shadow rays per light\")),",
          "          edPtr->Props.GetPropertyNum(std::string_view(\"Shadow precision (px)\")),",
          "          edPtr->Props.IsPropChecked(std::string_view(\"Colored lights\")),",
          "          edPtr->Props.GetPropertyNum(std::string_view(\"Light calculation frame skipping\")),",
          "          edPtr->Props.IsPropChecked(std::string_view(\"Fall back after a crash\")),",
          "          edPtr->Props.IsPropChecked(std::string_view(\"Write log files\")),",
          "          (int)edPtr->objSize.width, (int)edPtr->objSize.height);"]
    return "\n".join(L) + "\n"


def docs_md():
    def sig(title, params):
        t = title
        for i, (_t, n) in enumerate(params):
            t = t.replace("%%%d" % i, "<%s>" % n.split(" (")[0])
        return t
    out = ["# Lumen API reference", "",
           "Generated from `extension/gen_ext_json.py`. IDs are list positions and never change once released.",
           "Object parameters make Fusion run the action once for every selected instance of the chosen object.", ""]
    out += ["## Actions", "", "In the order of the action menu."]
    ids = {a.fn: a for a in ACTIONS}
    def walk(entries, path):
        for e in entries:
            if e == "---":
                continue
            if isinstance(e, str) and e.startswith("("):
                out.append("- *%s*" % e.strip("()"))
                continue
            if isinstance(e, tuple):
                out.append("")
                out.append("#" * min(6, 2 + len(path) + 1) + " " + " > ".join(path + [e[0]]))
                walk(e[1], path + [e[0]])
            else:
                a = ids[e]
                out.append("- **%s**: %s" % (a.label, sig(a.title, a.params)))
                for _t, n in a.params:
                    out.append("  - %s: %s" % (_t, n))
    walk(ACTION_MENU, [])
    out.append("")
    out += ["## Conditions", ""]
    for c in CONDITIONS:
        out.append("- **%s**%s: %s" % (c.label, " (trigger)" if c.trigger else "", sig(c.title, c.params)))
    out += ["", "## Expressions", ""]
    for e in EXPRESSIONS:
        ps = ", ".join(n.split(" (")[0] for _t, n in e.params)
        out.append("- **%s**: `%s%s)` returns %s" % (e.label, e.title, ps, e.ret))
    out += ["", "## Editor properties", ""]
    for kind, title, info, default, extra in PROPERTIES:
        if kind == "heading":
            out.append("- **%s** (heading): %s" % (title, info))
        else:
            if kind == "slider": what = "slider %d to %d" % extra
            elif kind == "spin": what = "number %d to %d" % extra
            elif kind == "combo": what = "list: " + ", ".join(extra)
            elif kind == "color": what = "colour"
            else: what = "checkbox"
            out.append("  - **%s** (%s): %s (default: %s)" % (title, what, info, default))
    return "\n".join(out) + "\n"


FAKE_LANG = {
    "About": {"Name": "DarkEdif Template", "Author": "x", "Comment": "x"},
    "ActionMenu": [["Sub", [0, "Example"]]], "ConditionMenu": [], "ExpressionMenu": [],
    "Actions": [{"Title": "x %0", "Parameters": [["Integer", "p"]]}],
    "Conditions": [{"Title": "c", "Triggered": False, "Parameters": []}],
    "Expressions": [{"Title": "e(", "Returns": "Integer", "Parameters": []}],
    "Properties": [{"Type": "Checkbox", "Title": "t", "DefaultState": False},
                   {"Type": "Editbox String", "Title": "s", "DefaultState": "x"}],
}
FAKE_TEMPLATE = {"Identifier": "EXMP", "Dependencies": [""], "UK English": FAKE_LANG, "French": FAKE_LANG}


def selfcheck(root):
    errs = []
    for kind, lst in (("action", ACTIONS), ("condition", CONDITIONS), ("expression", EXPRESSIONS)):
        names = [e.fn for e in lst]
        if len(set(names)) != len(names):
            errs.append("duplicate %s function names" % kind)
        if kind == "condition":
            labels = [e.label for e in lst]
            if len(set(labels)) != len(labels):
                errs.append("duplicate %s menu labels" % kind)
    def dup_labels(entries, path):                         # the same label twice in one submenu (other submenus may repeat it)
        labels = [e[1] for e in entries if isinstance(e, list) and e and isinstance(e[0], int) and not (len(e) > 2 and e[2] is True)]
        for l in set(labels):
            if labels.count(l) > 1: errs.append("menu %s lists '%s' twice" % (" > ".join(path), l))
        for e in entries:
            if isinstance(e, list) and e and isinstance(e[0], str): dup_labels(e[1:], path + [e[0]])
    dup_labels(action_menu(), ["actions"]); dup_labels(expression_menu(), ["expressions"])
    for kind, lst in (("action", ACTIONS), ("condition", CONDITIONS)):
        for i, e in enumerate(lst):                       # titles reference exactly the existing parameters
            used = {int(x) for x in re.findall(r"%(\d+)", e.title)}
            if used != set(range(len(e.params))):
                errs.append("%s %d (%s): title uses parameters %s but there are %d" % (kind, i, e.fn, sorted(used), len(e.params)))
    for c in CONDITIONS:
        if not c.title.startswith("%o"):
            errs.append("condition %s title should start with '%%o : '" % c.fn)
    for e in EXPRESSIONS:
        if not e.title.endswith("("):
            errs.append("expression %s title must end with '('" % e.fn)
        if e.ret == T and not e.title.endswith("$("):
            errs.append("text expression %s should end with '$('" % e.fn)
    sample = '{ // c\n\t"a": "x // not a comment, ]",\n\t/* block */ "b": [1, 2,],\n}\n'
    if load_jsonc(sample) != {"a": "x // not a comment, ]", "b": [1, 2]}:
        errs.append("load_jsonc does not handle comments / trailing commas correctly")
    built = build_json(FAKE_TEMPLATE)
    if built.get("Identifier") != IDENT or "French" in built or "Dependencies" not in built:
        errs.append("multi-language template not handled")
    if build_json(FAKE_LANG).get("Identifier") != IDENT:
        errs.append("flat template not handled")
    j = lang_of(built)
    for key, lst in (("ActionMenu", ACTIONS), ("ConditionMenu", CONDITIONS), ("ExpressionMenu", EXPRESSIONS)):
        ids = menu_ids(j[key])
        expected = [i for i, e in enumerate(lst) if e.fn not in RETIRED_ACTIONS]
        if sorted(ids) != expected:
            errs.append("%s must list every ID exactly once (missing %s, repeated %s)" % (
                key, sorted(set(expected) - set(ids)), sorted({i for i in ids if ids.count(i) > 1 or i not in expected})))
        for label in menu_labels(j[key]):                 # menu labels are plain words, never %0 placeholders
            if "%" in label:
                errs.append("%s label '%s' contains a placeholder" % (key, label))
    am = j["ActionMenu"]
    if am[0] != "---" or am[-1] != "---":
        errs.append("ActionMenu should start and end with a separator")
    def check_submenus(entries, path):
        # DarkEdif (LoadMenuJSON) treats ["Name", ...] as a submenu only when its second entry is a list; a submenu that
        # starts with "---" shows up as a single item called "---" (seen in Fusion) and everything in it is lost.
        for e in entries:
            if isinstance(e, list) and e and isinstance(e[0], str):
                if len(e) < 2 or not isinstance(e[1], list):
                    errs.append("submenu %s must start with an item, not %r" % (" > ".join(path + [e[0]]), e[1] if len(e) > 1 else None))
                check_submenus(e[1:], path + [e[0]])
    for key in ("ActionMenu", "ConditionMenu", "ExpressionMenu"):
        check_submenus(j[key], [key])
    names = [p[1] for p in PROPERTIES]
    if len(set(names)) != len(names):
        errs.append("duplicate property titles")
    for kind, title, info, default, extra in PROPERTIES:
        if kind == "combo" and default not in extra:
            errs.append("combo property %s: default %r is not one of its items" % (title, default))
        if kind in ("slider", "spin") and not (extra[0] <= default <= extra[1]):
            errs.append("slider property %s: default outside its range" % title)
    if any(p[0] in ("folder", "folderend") for p in PROPERTIES):
        errs.append("no folders: they make collapsible sections; use headings")
    ctor = ctor_inc()
    for kind, title, info, default, extra in PROPERTIES:   # every value property is read by the constructor
        if kind != "heading" and ('"%s"' % title.replace('"', '\\"')) not in ctor:
            errs.append("property %s is never read in LumenCtor.inc" % title)
    # C++ definitions must match the spec's signatures
    cpp = open(os.path.join(root, "extension", "LumenExt.cpp"), encoding="utf-8").read()
    defs = {}
    for m in re.finditer(r"^[\w\s\*:]+?\bExtension::(\w+)\s*\(([^)]*)\)\s*\{", cpp, re.M):
        args = [a.strip() for a in m.group(2).split(",") if a.strip() and a.strip() != "void"]
        defs[m.group(1)] = [re.sub(r"\s*\b\w+$", "", a).replace(" ", "") if a.count(" ") else a for a in args]
    norm = {I: "int", F: "float", T: "constTCHAR*", O: "RunObject*"}
    for lst in (ACTIONS, CONDITIONS, EXPRESSIONS):
        for e in lst:
            if e.fn not in defs:
                errs.append("no definition of Extension::%s in LumenExt.cpp" % e.fn); continue
            want = [norm[t] for t, _n in e.params]
            got = defs[e.fn]
            if len(got) != len(want) or any(g != w for g, w in zip(got, want)):
                errs.append("signature mismatch for %s: spec %s, cpp %s" % (e.fn, want, got))
    if errs:
        print("SELFCHECK FAILED"); [print(" -", e) for e in errs]; return 1
    print("selfcheck ok: %d actions, %d conditions, %d expressions" % (len(ACTIONS), len(CONDITIONS), len(EXPRESSIONS)))
    return 0


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--template"); ap.add_argument("--out"); ap.add_argument("--docs")
    ap.add_argument("--selfcheck", action="store_true")
    a = ap.parse_args()
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    if a.selfcheck:
        rc = selfcheck(root)
        if a.docs:
            open(a.docs, "w", encoding="utf-8").write(docs_md())
        sys.exit(rc)
    if not (a.template and a.out):
        ap.error("--template and --out are required")
    with open(a.template, encoding="utf-8-sig") as f:
        tmpl = load_jsonc(f.read())
    outline(tmpl)
    base = lang_of(tmpl) if split_langs(tmpl) else tmpl
    missing = [n for n in ("Actions", "Conditions", "Expressions") if not isinstance(base.get(K(base, n)), list)]
    if missing:
        sys.exit("ERROR: the template DarkExt.json has no %s list(s), so its schema is not what this script expects. "
                 "Refusing to generate a guessed schema. See the outline printed above (and "
                 "template-reference/DarkExt.json in the diagnostics artifact)." % ", ".join(missing))
    os.makedirs(a.out, exist_ok=True)
    with open(os.path.join(a.out, "DarkExt.json"), "w", encoding="utf-8") as f:
        json.dump(build_json(tmpl), f, indent="\t")
    open(os.path.join(a.out, "LumenMembers.inc"), "w", encoding="utf-8").write(members_inc())
    open(os.path.join(a.out, "LumenCtor.inc"), "w", encoding="utf-8").write(ctor_inc())
    if a.docs:
        open(a.docs, "w", encoding="utf-8").write(docs_md())
    print("generated DarkExt.json and .inc files in", a.out)


if __name__ == "__main__":
    main()
