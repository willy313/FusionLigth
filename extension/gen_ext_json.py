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
  gen_ext_json.py --selfcheck        (offline: consistency checks against LumenExt.cpp and its parts)
"""
import argparse, copy, json, os, re, sys

IDENT = "LUMN"          # four characters, unique. Never change after release.
NAME = "Lumen"
# (no plain ' or " in these: the SDK hands them to the compiler as macros, and a plain apostrophe broke the build)
AUTHOR = "Highberg\u2019s extension slop"
COMMENT = "Fast 2D lighting with shadows. Needs the Direct3D 11 display mode. Coded with Claude"
COPYRIGHT = ""          # (blank)
URL = ""                # (blank)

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
 Act("CreateLightAtPosition", "Create light at position", "Create light %0 at X=%1, Y=%2, radius %3, brightness %4",
     [(I, "Light ID (-1 = a new ID; LastCreatedLightID gives it)"),
      (F, "X position"), (F, "Y position"), (F, "Radius in pixels"), (F, "Brightness in percent (0 to 100)")], "Lights"),
 Act("CreateLightAtObject", "Create and attach light at object",
     "Create light %0 on %1, radius %2, brightness %3, offset X=%4, Y=%5",
     [(I, "Light ID (-1 = a new ID; LastCreatedLightID gives it)"),
      (O, "Object to attach the light to"), (F, "Radius in pixels"),
      (F, "Brightness in percent (0 to 100)"), (F, "Offset X from the object's hot spot"), (F, "Offset Y from the object's hot spot")], "Lights"),
 Act("CreateEmissiveLightAtObject", "Create emissive light at object",
     "Create emissive light %0 on %1, radius %2, brightness %3, glow %4 percent, color mode %5",
     [(I, "Light ID (-1 = a new ID; LastCreatedLightID gives it)"),
      (O, "Object that gives off the light (its image, or the collision mask of another extension)"),
      (F, "Radius in pixels, from the edge of the object's shape"), (F, "Brightness in percent (0 to 100)"),
      (F, "Glow in percent: how bright the object itself shows (0 to 100)"),
      (I, "Color mode (0 = average color, 1 = each part its own color, 2 = white)")], "Lights"),

 Act("RemoveLight", "Remove light", "Remove light %0", [(I, "Light ID")], "Lights"),
 Act("RemoveAllLights", "Remove all lights", "Remove all lights", [], "Lights"),
 Act("SetLightShapeCircle", "Circle", "Set light %0 to a circle, radius %1", [(I, "Light ID"), (F, "Radius in pixels")], "Lights"),
 Act("SetLightShapeEllipse", "Ellipse", "Set light %0 to an ellipse, X radius %1, Y radius %2",
     [(I, "Light ID"), (F, "X radius in pixels"), (F, "Y radius in pixels")], "Lights"),
 Act("SetLightShapeRectangle", "Rectangle", "Set light %0 to a rectangle, X radius %1, Y radius %2",
     [(I, "Light ID"), (F, "X radius in pixels (half the width)"), (F, "Y radius in pixels (half the height)")], "Lights"),
 Act("SetLightShapeCone", "Cone", "Set light %0 to a cone, reach %1, width %2",
     [(I, "Light ID"), (F, "Reach in pixels"), (F, "Width in degrees (1 to 360)")], "Lights"),
 Act("SetLightPosition", "Set light position", "Set position of light %0 to X=%1, Y=%2", [(I, "Light ID"), (F, "X position"), (F, "Y position")], "Lights"),
 Act("SetLightAngle", "Set light angle", "Set angle of light %0 to %1",
     [(I, "Light ID"), (F, "Angle in degrees (0 = right, 90 = up)")], "Lights"),
 Act("SetLightEnabled", "Enable / disable light", "Set light %0 on: %1", [(I, "Light ID"), (I, "On or off (1 = on, 0 = off)")], "Lights"),
 Act("SetLightBrightness", "Set light brightness", "Set brightness of light %0 to %1", [(I, "Light ID"), (F, "Brightness in percent (0 = off, 100 = full)")], "Lights"),
 Act("SetLightColor", "Set light color", "Set color of light %0 to R=%1, G=%2, B=%3",
     [(I, "Light ID"), (I, "Red (0 to 255)"), (I, "Green (0 to 255)"), (I, "Blue (0 to 255)")], "Lights"),
 Act("SetLightCenterFade", "Set center fade", "Set center fade of light %0 to %1",
     [(I, "Light ID"), (F, "Center fade (1 = even, 2 = smooth, higher = a bright core)")], "Lights"),
 Act("SetLightEdgeFade", "Set edge fade", "Set edge fade of light %0 to %1",
     [(I, "Light ID"), (F, "Edge fade in pixels (0 = a hard outline)")], "Lights"),
 Act("AddLightMask", "Add light mask", "Set mask %7 of light %0 to animation %2, direction %3 of %1, %4 fps, loop %5, start frame %6, quality %8",
     [(I, "Light ID"), (O, "Active object whose animation is the mask (dark parts block light)"), (I, "Animation number (0 = Stopped, 1 = Walking, ...)"), (I, "Direction (0 to 31)"),
      (F, "Frames per second"), (I, "Loop (1 = on, 0 = off)"), (I, "Start frame (-1 = random)"), (I, "Mask slot (0 or 1)"), (I, "Image quality (0 = 32 x 32 pixels, 1 = 64, 2 = 128, 3 = 256, 4 = 512; higher uses more memory)")], "Lights"),
 Act("RemoveLightMask", "Remove light mask", "Remove mask %1 of light %0",
     [(I, "Light ID"), (I, "Mask slot (0 or 1; -1 = both)")], "Lights"),
 Act("SetLightMaskPosition", "Set mask position", "Set position of mask %1 of light %0 to X %2, Y %3",
     [(I, "Light ID"), (I, "Mask slot (0 or 1)"),
      (F, "X offset in pixels from the light's center (positive = right)"),
      (F, "Y offset in pixels from the light's center (positive = down)")], "Lights"),
 Act("SetLightMaskAngle", "Set mask angle", "Set angle of mask %1 of light %0 to %2 degrees",
     [(I, "Light ID"), (I, "Mask slot (0 or 1)"),
      (F, "Angle in degrees (counter-clockwise)")], "Lights"),
 Act("SetLightMaskScale", "Set mask scale", "Set scale of mask %1 of light %0 to X %2, Y %3",
     [(I, "Light ID"), (I, "Mask slot (0 or 1)"),
      (F, "X scale (1 = fills the light, 2 = twice as big, 0.5 = half)"), (F, "Y scale (1 = fills the light)")], "Lights"),
 Act("SetLightMaskMotion", "Set mask motion", "Set motion of mask %1 of light %0 to X %2, Y %3 pixels per second, turning %4 degrees per second",
     [(I, "Light ID"), (I, "Mask slot (0 or 1)"),
      (F, "X speed in pixels per second (negative = left)"),
      (F, "Y speed in pixels per second (negative = up)"),
      (F, "Turning speed in degrees per second (positive = counter-clockwise)")], "Lights"),
 Act("SetLightMaskTiling", "Set mask tiling", "Set tiling of mask %1 of light %0 to %2",
     [(I, "Light ID"), (I, "Mask slot (0 or 1)"),
      (I, "Tiling (1 = the image repeats, as it does by default; 0 = one image, plain light around it)")], "Lights"),
 Act("AddLightProjection", "Add light projection", "Set projection %7 of light %0 to animation %2, direction %3 of %1, %4 fps, loop %5, start frame %6, quality %8",
     [(I, "Light ID"), (O, "Active object whose animation is projected (its colors tint the light)"), (I, "Animation number (0 = Stopped, 1 = Walking, ...)"), (I, "Direction (0 to 31)"),
      (F, "Frames per second"), (I, "Loop (1 = on, 0 = off)"), (I, "Start frame (-1 = random)"), (I, "Projection slot (0 or 1)"), (I, "Image quality (0 = 32 x 32 pixels, 1 = 64, 2 = 128, 3 = 256, 4 = 512; higher uses more memory)")], "Lights"),
 Act("RemoveLightProjection", "Remove light projection", "Remove projection %1 of light %0",
     [(I, "Light ID"), (I, "Projection slot (0 or 1; -1 = both)")], "Lights"),
 Act("SetLightProjectionPosition", "Set projection position", "Set position of projection %1 of light %0 to X %2, Y %3",
     [(I, "Light ID"), (I, "Projection slot (0 or 1)"),
      (F, "X offset in pixels from the light's center (positive = right)"),
      (F, "Y offset in pixels from the light's center (positive = down)")], "Lights"),
 Act("SetLightProjectionAngle", "Set projection angle", "Set angle of projection %1 of light %0 to %2 degrees",
     [(I, "Light ID"), (I, "Projection slot (0 or 1)"),
      (F, "Angle in degrees (counter-clockwise)")], "Lights"),
 Act("SetLightProjectionScale", "Set projection scale", "Set scale of projection %1 of light %0 to X %2, Y %3",
     [(I, "Light ID"), (I, "Projection slot (0 or 1)"),
      (F, "X scale (1 = fills the light, 2 = twice as big, 0.5 = half)"), (F, "Y scale (1 = fills the light)")], "Lights"),
 Act("SetLightProjectionMotion", "Set projection motion", "Set motion of projection %1 of light %0 to X %2, Y %3 pixels per second, turning %4 degrees per second",
     [(I, "Light ID"), (I, "Projection slot (0 or 1)"),
      (F, "X speed in pixels per second (negative = left)"),
      (F, "Y speed in pixels per second (negative = up)"),
      (F, "Turning speed in degrees per second (positive = counter-clockwise)")], "Lights"),
 Act("SetLightProjectionTiling", "Set projection tiling", "Set tiling of projection %1 of light %0 to %2",
     [(I, "Light ID"), (I, "Projection slot (0 or 1)"),
      (I, "Tiling (1 = the image repeats, as it does by default; 0 = one image, plain light around it)")], "Lights"),
 Act("SetLightSoftShadow", "Soft shadow", "Set soft shadow of light %0 to %1",
     [(I, "Light ID"), (F, "Soft shadow: the light's size in pixels (0 = hard, up to 255)")], "Lights"),
 Act("SetLightHaze", "Haze", "Set haze of light %0 to %1, streaks %2 percent",
     [(I, "Light ID"), (F, "Haze in percent (0 = none): a veil of light, like light in dusty air"),
      (F, "Streaks in percent (0 = an even veil)")], "Lights"),
 Act("SetLightDust", "Dust particles", "Set dust of light %0 to %1 per 100x100 px, size %2 to %3 px, speed %4 to %5 px/s, direction %6, brightness %7 percent",
     [(I, "Light ID"),
      (F, "Particles per 100 x 100 pixels (0 = no dust, up to 100)"),
      (F, "Smallest size in pixels"),
      (F, "Largest size in pixels"),
      (F, "Slowest speed in pixels per second"),
      (F, "Fastest speed in pixels per second"),
      (F, "Drift direction in degrees (0 = right, 90 = up, -1 = no drift)"),
      (F, "Brightness in percent of the light (0 to 100)")], "Lights"),
 Act("SetLightArea", "Area light", "Set area light of light %0 to %1 percent, fade %2 s, hide lights not in fill %3",
     [(I, "Light ID"), (F, "Area light in percent of the brightness (0 = off): fills the whole room. For only the fill, set the light's radius to 0"),
      (F, "Fade in seconds when the room changes, e.g. a door opens (0 = at once)"),
      (I, "Hide lights not in fill (1 = on: all outside the fill is dark, 0 = off)")], "Lights"),
 Act("SetLightSpill", "Light spill", "Set light spill of light %0 to %1 percent",
     [(I, "Light ID"), (F, "Light spill in percent of the brightness (0 = off): fills open space in reach, round corners too")], "Lights"),
 Act("SetLightLensFlare", "Lens flare", "Set lens flare of light %0 to %1 percent, size %2 px, star points %3",
     [(I, "Light ID"), (F, "Strength in percent (0 = off): a glare, a star and ghosts"),
      (F, "Size of the glare in pixels (4 to 2048; 64 = default)"),
      (I, "Star points (0 = no star, up to 16; 6 = default)")], "Lights"),
 Act("SetLightShadows", "Set light shadows", "Set shadows of light %0 to %1",
     [(I, "Light ID"), (I, "Shadows (0 = off: shines through walls, 1 = on, 2 = walls only: walls stay dark but cast no shadow)")], "Lights"),
 Act("SetLightDepthIntoWalls", "Set light depth into walls", "Set depth into walls of light %0 to %1, fade %2",
     [(I, "Light ID"), (F, "Depth into walls in pixels: how far it lights the wall faces (0 = none, up to 256)"),
      (F, "Fade in pixels: the last part of that depth fades to dark (0 = a sharp edge, the depth or more = from the surface)")], "Lights"),
 Act("SetGlobalIllumination", "Set global illumination", "Set global illumination to %0 percent, reach %1 px, depth into walls %2",
     [(F, "Strength in percent of the light hitting walls (0 = off, 100 = as bright)"),
      (F, "Reach in pixels (16 to 2048; 0 = 160)"),
      (F, "Depth into walls in pixels (-1 = the same as the lights)")], "Effects"),
 Act("SetBloom", "Set bloom", "Set bloom to %0 percent, from brightness %1, size %2",
     [(F, "Strength in percent (0 = off, 100 = normal, up to 500)"),
      (F, "Brightness from which the picture glows, in percent (0 = everything, 70 = bright parts, 100 = almost nothing)"),
      (F, "Size of the glow in pixels (8 to 256; 64 = default)")], "Effects"),
 Act("SetDithering", "Set dithering", "Set dithering to %0 steps, pattern size %1",
     [(I, "Brightness steps between dark and fully lit (0 = off, up to 32; fewer = more retro)"),
      (I, "Size of a dot in pixels (1 to 16): the pixel size of your graphics fits best. 1 is the slowest")], "Effects"),
 Act("AttachLightToObject", "Attach light to object", "Attach light %0 to %1, offset X=%2, Y=%3",
     [(I, "Light ID"), (O, "Object to follow"), (F, "Offset X from the object's hot spot"), (F, "Offset Y from the object's hot spot")], "Lights"),
 Act("DetachLight", "Detach light from object", "Detach light %0 from its object", [(I, "Light ID")], "Lights"),
 Act("AddShadowAtObject", "Add shadow at object", "Add shadow at %0",
     [(O, "Object that casts shadows (an Active, or another extension's object such as a tile map)")], "Shadows"),
 Act("AddShadowAtRectangle", "Add shadow at custom rectangle", "Add shadow at custom rectangle X=%0, Y=%1, %2 x %3, Lumen layer %4",
     [(I, "X position (left edge)"), (I, "Y position (top edge)"), (I, "Width"), (I, "Height"), (I, "Lumen layer")], "Shadows"),
 Act("SetBackdropObstacleShadows", "Set shadows on backdrop obstacles", "Set shadows on backdrop obstacles: %0, Lumen layer %1",
     [(I, "Shadows on backdrop obstacles (1 = on, 0 = off)"), (I, "Lumen layer (-1 = all)")], "Shadows"),
 Act("SetBackdropPlatformShadows", "Set shadows on backdrop platforms", "Set shadows on backdrop platforms: %0",
     [(I, "Shadows on backdrop platforms (1 = on, 0 = off)")], "Shadows"),
 Act("SetBackdropFusionLayer", "Set Fusion layer of backdrop shadows", "Set Fusion layer of backdrop shadows to %0",
     [(I, "Fusion layer whose backdrops cast shadows (0 = all layers that scroll with the frame)")], "Shadows"),
 Act("RefreshBackdropShadows", "Refresh shadows on backdrops", "Refresh shadows on backdrops", [], "Shadows"),
 Act("RemoveShadowAtObject", "Remove shadow at object", "Remove shadow at %0", [(O, "Object that stops casting shadows")], "Shadows"),
 Act("RemoveShadowAtRectangle", "Remove shadow at custom rectangle", "Remove shadow at custom rectangle X=%0, Y=%1, %2 x %3",
     [(I, "X position (left edge)"), (I, "Y position (top edge)"), (I, "Width"), (I, "Height")], "Shadows"),
 Act("RemoveShadowsAtAllObjects", "Remove shadows at all objects", "Remove shadows at all objects", [], "Shadows"),
 Act("RemoveShadowsAtAllRectangles", "Remove shadows at all custom rectangles", "Remove shadows at all custom rectangles on Lumen layer %0",
     [(I, "Lumen layer (-1 = all)")], "Shadows"),
 Act("SetExactObjectShapes", "Use exact object shapes for shadows", "Use exact object shapes for shadows: %0",
     [(I, "Exact shapes (1 = on, 0 = off: rectangles, slightly faster)")], "Shadows"),
 Act("SetObjectHeight", "Set object height", "Set height of %0 to %1",
     [(O, "Object"),
      (F, "Height in pixels (0 = full height). Higher lights cast shorter shadows from it")], "Height (z-axis)"),
 Act("SetLightHeight", "Set light height", "Set height of light %0 to %1",
     [(I, "Light ID"), (F, "Height in pixels (0 = none). Lower objects cast shorter shadows from it")], "Height (z-axis)"),
 Act("SetBackdropHeight", "Set backdrop height", "Set height of all backdrops to %0",
     [(F, "Height in pixels (0 = full height). Higher lights shine over them")], "Height (z-axis)"),
 Act("SetLightLumenLayer", "Set light Lumen layer", "Set Lumen layer of light %0 to %1", [(I, "Light ID"), (I, "Lumen layer")], "Lights"),
 Act("SetObjectLumenLayer", "Set object Lumen layer", "Set Lumen layer of %0 to %1",
     [(O, "Object (one without a shadow yet: kept for when it gets one)"), (I, "Lumen layer")], "Shadows"),
 Act("SetAmbientBrightness", "Set ambient brightness", "Set ambient brightness to %0",
     [(F, "Ambient brightness in percent (0 = pitch black, 100 = full light in the ambient color)")], "Ambient light"),
 Act("SetAmbientColor", "Set ambient color", "Set ambient color to R=%0, G=%1, B=%2",
     [(I, "Red (0 to 255) of the ambient light (255, 255, 255 = white, black = no light)"), (I, "Green (0 to 255) of the ambient light"), (I, "Blue (0 to 255) of the ambient light")], "Ambient light"),
 Act("SetLightmapPixelSize", "Set lightmap pixel size", "Set lightmap pixel size to %0",
     [(I, "Lightmap pixel size (1 = sharpest, 2 = balanced, up to 16 = fastest)")], "Performance"),
 Act("SetShadowRaysPerLight", "Set shadow rays per light", "Set shadow rays per light to %0",
     [(I, "Most shadow rays per light (32 to 4095; 1024 = default; more = smoother shadows)")], "Performance"),
 Act("SetShadowPrecision", "Set shadow precision", "Set shadow precision to %0",
     [(I, "Shadow precision in pixels (1 = pixel by pixel, 2 = balanced, up to 16)")], "Performance"),
 Act("SetColoredLights", "Set colored lights", "Set colored lights: %0",
     [(I, "Colored lights (1 = on, 0 = off: every light is white)")], "Performance"),
 Act("SetFrameSkipping", "Set light calculation frame skipping", "Set light calculation frame skipping to %0",
     [(I, "Most frames the lighting may skip when it is slow (0 = never, 3 = default)")], "Performance"),
 Act("SetLightImageMemoryLimit", "Set light image memory limit", "Set light image memory limit to %0 MB",
     [(F, "Memory limit for masks and projections, in MB")], "Performance"),
 Act("CreateCrashReport", "Create crash report", "Create crash report at %0",
     [(T, "Report file path, e.g. Appdir$ + \"lumen-crash.txt\" (written only if Lumen crashes)")], "Performance"),
 Act("CreateLogFile", "Create log file", "Create log file at %0",
     [(T, "Log file path, e.g. Appdir$ + \"lumen-log.txt\" (at most once a second)")], "Performance"),
]

HEADER_ID_FN = "CreateLightAtPosition"   # menu category lines like "(Brightness and color)": greyed items (cannot be chosen) need some action's ID

# The action menu, in the order it appears in Fusion. Names are action functions; "---" is a separator line, which
# keeps Lumen's actions apart from Fusion's own entries above and below them.
ACTION_MENU = [
 "---",
 ("Lights", [
   ("Create or remove lights", ["CreateLightAtPosition", "CreateLightAtObject", "CreateEmissiveLightAtObject", "---", "RemoveLight", "RemoveAllLights"]),
   ("Update light", [
     "(Shape and position)",                     # no separator first: DarkEdif needs an item first to see a submenu
     ("Set light shape and size", ["SetLightShapeCircle", "SetLightShapeEllipse", "SetLightShapeRectangle", "SetLightShapeCone"]),
     "SetLightPosition", "SetLightAngle",
     "---", "(Brightness and color)",
     "SetLightEnabled", "SetLightBrightness", "SetLightColor",
     ("Set light fade", ["SetLightCenterFade", "SetLightEdgeFade"]),
     "---", "(Effects)",
     ("Light mask", ["AddLightMask", "RemoveLightMask", "---",
                     "SetLightMaskPosition", "SetLightMaskAngle", "SetLightMaskScale", "SetLightMaskMotion", "SetLightMaskTiling"]),
     ("Light projection", ["AddLightProjection", "RemoveLightProjection", "---",
                           "SetLightProjectionPosition", "SetLightProjectionAngle", "SetLightProjectionScale", "SetLightProjectionMotion", "SetLightProjectionTiling"]),
     ("Light effect", ["(Effects on individual lights)", "SetLightSoftShadow", "SetLightHaze", "SetLightDust", "SetLightArea", "SetLightSpill", "SetLightLensFlare"]),
     "---", "(Walls and shadows)",
     "SetLightShadows", "SetLightDepthIntoWalls",
   ]),
   ("Global light effects", ["SetGlobalIllumination", "SetBloom", "SetDithering"]),
   ("Attach or detach lights", ["AttachLightToObject", "DetachLight"]),
 ]),
 ("Shadows", [
   ("Add shadow casting objects", [
     "AddShadowAtObject", "AddShadowAtRectangle",
     ("Add shadow at backdrops", ["SetBackdropObstacleShadows", "SetBackdropPlatformShadows", "SetBackdropFusionLayer", "---", "RefreshBackdropShadows"]),
   ]),
   ("Remove shadow casting objects", ["RemoveShadowAtObject", "RemoveShadowAtRectangle", "---", "RemoveShadowsAtAllObjects", "RemoveShadowsAtAllRectangles"]),
   ("Shadow settings", ["SetExactObjectShapes"]),
 ]),
 ("Height and layers", [
   "(Height / Z-axis)",                          # (an item first: see Update light)
   "SetObjectHeight", "SetLightHeight", "SetBackdropHeight",
   "---", "(Lumen layer)",
   "SetLightLumenLayer", "SetObjectLumenLayer",
 ]),
 ("Ambient light", ["SetAmbientBrightness", "SetAmbientColor"]),
 ("Performance", ["SetLightmapPixelSize", "SetShadowRaysPerLight", "SetShadowPrecision", "SetColoredLights", "SetFrameSkipping", "SetLightImageMemoryLimit"]),
 ("Lumen debug", ["CreateCrashReport", "CreateLogFile"]),
 "---",
]

CONDITIONS = [
 Cond("OnLightCreated", "On light created", "%o : On light created", [], True, "Lights"),
 Cond("LightExists", "Light exists", "%o : Light %0 exists", [(I, "Light ID")], False, "Lights"),
 Cond("LightIsInsideObstacle", "Light is inside an obstacle", "%o : Light %0 is inside an obstacle",
      [(I, "Light ID")], False, "Lights"),
 # Light amounts: 0 to 100 percent = how bright the spot shows (0 = as dark as the darkness, 100 = fully lit). Object
 # conditions keep the instances that pass (negated: those that do not); the object's own shape does not shadow it.
 Cond("ObjectIsLit", "Object is lit (all lights)", "%o : %0 is lit at least %1 (where: %2)",
      [(O, "Object (negate the condition for those in the dark)"),
       (F, "Light amount in percent (0 = dark, 100 = fully lit)"),
       (I, "Where to check (0 = hot spot, 1 = center, 2 = most lit area)")], False, "Measure light amount"),
 Cond("ObjectIsLitBy", "Object is lit (single light)", "%o : %0 is lit at least %2 by light %1 (where: %3)",
      [(O, "Object (negate the condition for those in the dark)"), (I, "Light ID"),
       (F, "Light amount in percent, from this light alone (0 to 100)"),
       (I, "Where to check (0 = hot spot, 1 = center, 2 = most lit area)")], False, "Measure light amount"),
 Cond("PointIsLit", "Position is lit (all lights)", "%o : (%0, %1) is lit at least %2",
      [(F, "X position"), (F, "Y position"),
       (F, "Light amount in percent (0 = dark, 100 = fully lit)")], False, "Measure light amount"),
 Cond("PointIsLitBy", "Position is lit (single light)", "%o : (%1, %2) is lit at least %3 by light %0",
      [(I, "Light ID"), (F, "X position"), (F, "Y position"),
       (F, "Light amount in percent, from this light alone (0 to 100)")], False, "Measure light amount"),
]

# The condition menu, laid out like the action menu.
CONDITION_MENU = [
 "---",                                     # (separators keep Lumen's conditions apart from Fusion's own entries)
 "OnLightCreated", "LightExists", "LightIsInsideObstacle",
 ("Measure light amount", ["ObjectIsLit", "ObjectIsLitBy", "---", "PointIsLit", "PointIsLitBy"]),
 "---",
]

EXPRESSIONS = [
 Exp("LastCreatedLightID", "ID of the last created light", "LastCreatedLightID(", I, [], "Lights"),
 Exp("NumberOfLights", "Number of lights", "NumberOfLights(", I, [], "Lights"),
 Exp("NumberOfLightsOnScreen", "Number of lights on screen", "NumberOfLightsOnScreen(", I, [], "Lights"),
 Exp("GlobalIllumination", "Global illumination", "GlobalIllumination(", F, [], "Effects"),
 Exp("GlobalIlluminationReach", "Global illumination reach", "GlobalIlluminationReach(", F, [], "Effects"),
 Exp("GlobalIlluminationDepth", "Global illumination depth into walls", "GlobalIlluminationDepth(", F, [], "Effects"),
 Exp("Bloom", "Bloom", "Bloom(", F, [], "Effects"),
 Exp("BloomBrightness", "Bloom brightness", "BloomBrightness(", F, [], "Effects"),
 Exp("BloomSize", "Bloom size", "BloomSize(", F, [], "Effects"),
 Exp("DitheringSteps", "Dithering steps", "DitheringSteps(", I, [], "Effects"),
 Exp("DitheringPatternSize", "Dithering pattern size", "DitheringPatternSize(", I, [], "Effects"),
 Exp("LightShape", "Shape", "LightShape$(", T, [(I, "Light ID")], "Lights"),
 Exp("LightX", "X position", "LightX(", F, [(I, "Light ID")], "Lights"),
 Exp("LightY", "Y position", "LightY(", F, [(I, "Light ID")], "Lights"),
 Exp("LightReach", "Reach (radius)", "LightReach(", F, [(I, "Light ID")], "Lights"),
 Exp("LightRadiusX", "X radius", "LightRadiusX(", F, [(I, "Light ID")], "Lights"),
 Exp("LightRadiusY", "Y radius", "LightRadiusY(", F, [(I, "Light ID")], "Lights"),
 Exp("LightConeWidth", "Cone width", "LightConeWidth(", F, [(I, "Light ID")], "Lights"),
 Exp("LightAngle", "Angle", "LightAngle(", F, [(I, "Light ID")], "Lights"),
 Exp("LightEnabled", "Enabled", "LightEnabled(", I, [(I, "Light ID")], "Lights"),
 Exp("LightBrightness", "Brightness", "LightBrightness(", F, [(I, "Light ID")], "Lights"),
 Exp("LightColor", "Color", "LightColor(", I, [(I, "Light ID")], "Lights"),
 Exp("LightCenterFade", "Center fade", "LightCenterFade(", F, [(I, "Light ID")], "Lights"),
 Exp("LightEdgeFade", "Edge fade", "LightEdgeFade(", F, [(I, "Light ID")], "Lights"),
 Exp("LightMaskFrame", "Mask frame", "LightMaskFrame(", I, [(I, "Light ID"), (I, "Mask slot (0 or 1; gives -1 when it holds no mask)")], "Lights"),
 Exp("LightMaskX", "Mask X offset (pixels)", "LightMaskX(", F, [(I, "Light ID"), (I, "Mask slot (0 or 1)")], "Lights"),
 Exp("LightMaskY", "Mask Y offset (pixels)", "LightMaskY(", F, [(I, "Light ID"), (I, "Mask slot (0 or 1)")], "Lights"),
 Exp("LightMaskAngle", "Mask angle (degrees)", "LightMaskAngle(", F, [(I, "Light ID"), (I, "Mask slot (0 or 1)")], "Lights"),
 Exp("LightMaskScaleX", "Mask scale X", "LightMaskScaleX(", F, [(I, "Light ID"), (I, "Mask slot (0 or 1)")], "Lights"),
 Exp("LightMaskScaleY", "Mask scale Y", "LightMaskScaleY(", F, [(I, "Light ID"), (I, "Mask slot (0 or 1)")], "Lights"),
 Exp("LightMaskSpeedX", "Mask speed X (pixels per second)", "LightMaskSpeedX(", F, [(I, "Light ID"), (I, "Mask slot (0 or 1)")], "Lights"),
 Exp("LightMaskSpeedY", "Mask speed Y (pixels per second)", "LightMaskSpeedY(", F, [(I, "Light ID"), (I, "Mask slot (0 or 1)")], "Lights"),
 Exp("LightMaskTurnSpeed", "Mask turning speed (degrees per second)", "LightMaskTurnSpeed(", F, [(I, "Light ID"), (I, "Mask slot (0 or 1)")], "Lights"),
 Exp("LightProjectionFrame", "Projection frame", "LightProjectionFrame(", I, [(I, "Light ID"), (I, "Projection slot (0 or 1; gives -1 when it holds none)")], "Lights"),
 Exp("LightProjectionX", "Projection X offset (pixels)", "LightProjectionX(", F, [(I, "Light ID"), (I, "Projection slot (0 or 1)")], "Lights"),
 Exp("LightProjectionY", "Projection Y offset (pixels)", "LightProjectionY(", F, [(I, "Light ID"), (I, "Projection slot (0 or 1)")], "Lights"),
 Exp("LightProjectionAngle", "Projection angle (degrees)", "LightProjectionAngle(", F, [(I, "Light ID"), (I, "Projection slot (0 or 1)")], "Lights"),
 Exp("LightProjectionScaleX", "Projection scale X", "LightProjectionScaleX(", F, [(I, "Light ID"), (I, "Projection slot (0 or 1)")], "Lights"),
 Exp("LightProjectionScaleY", "Projection scale Y", "LightProjectionScaleY(", F, [(I, "Light ID"), (I, "Projection slot (0 or 1)")], "Lights"),
 Exp("LightProjectionSpeedX", "Projection speed X (pixels per second)", "LightProjectionSpeedX(", F, [(I, "Light ID"), (I, "Projection slot (0 or 1)")], "Lights"),
 Exp("LightProjectionSpeedY", "Projection speed Y (pixels per second)", "LightProjectionSpeedY(", F, [(I, "Light ID"), (I, "Projection slot (0 or 1)")], "Lights"),
 Exp("LightProjectionTurnSpeed", "Projection turning speed (degrees per second)", "LightProjectionTurnSpeed(", F, [(I, "Light ID"), (I, "Projection slot (0 or 1)")], "Lights"),
 Exp("LightSoftShadow", "Soft shadow", "LightSoftShadow(", F, [(I, "Light ID")], "Lights"),
 Exp("LightHaze", "Haze", "LightHaze(", F, [(I, "Light ID")], "Lights"),
 Exp("LightHazeStreaks", "Haze streaks", "LightHazeStreaks(", F, [(I, "Light ID")], "Lights"),
 Exp("LightDustDensity", "Dust density", "LightDustDensity(", F, [(I, "Light ID")], "Lights"),
 Exp("LightArea", "Area light", "LightArea(", F, [(I, "Light ID")], "Lights"),
 Exp("LightSpill", "Light spill", "LightSpill(", F, [(I, "Light ID")], "Lights"),
 Exp("LightLensFlare", "Lens flare", "LightLensFlare(", F, [(I, "Light ID")], "Lights"),
 Exp("LightGlow", "Emissive glow", "LightGlow(", F, [(I, "Light ID (gives 0 for a light that is not emissive)")], "Lights"),

 Exp("LightShadows", "Shadows", "LightShadows(", I, [(I, "Light ID (gives 0 = off, 1 = on, 2 = walls only)")], "Lights"),
 Exp("LightDepthIntoWalls", "Depth into walls", "LightDepthIntoWalls(", F, [(I, "Light ID")], "Lights"),
 Exp("LightDepthFade", "Depth into walls fade", "LightDepthFade(", F, [(I, "Light ID")], "Lights"),
 Exp("LightHeight", "Light height", "LightHeight(", F, [(I, "Light ID")], "Height (z-axis)"),
 Exp("ObjectHeight", "Object height", "ObjectHeight(", F, [(I, "Fixed value of the object")], "Height (z-axis)"),
 Exp("BackdropHeight", "Backdrop height", "BackdropHeight(", F, [], "Height (z-axis)"),
 Exp("LightLumenLayer", "Lumen layer", "LightLumenLayer(", I, [(I, "Light ID")], "Lights"),
 Exp("ObjectLumenLayer", "Object Lumen layer", "ObjectLumenLayer(", I, [(I, "Fixed value of the object (gives -1 when it casts no shadow)")], "Height and layers"),
 # (per instance: Fixed("Object") in an object's action gives each instance its own value; -1 = no such object)
 Exp("LightAmountAtObject", "Light amount at object (all lights)", "LightAmountAtObject(", F,
     [(I, "Fixed value of the object"), (I, "Where to check (0 = hot spot, 1 = center, 2 = most lit area)")], "Measure light amount"),
 Exp("LightAmountAtObjectByLight", "Light amount at object (single light)", "LightAmountAtObjectByLight(", F,
     [(I, "Light ID"), (I, "Fixed value of the object"), (I, "Where to check (0 = hot spot, 1 = center, 2 = most lit area)")], "Measure light amount"),
 Exp("LightAmountAtPosition", "Light amount at position (all lights)", "LightAmountAtPosition(", F,
     [(F, "X position"), (F, "Y position")], "Measure light amount"),
 Exp("LightAmountAtPositionByLight", "Light amount at position (single light)", "LightAmountAtPositionByLight(", F,
     [(I, "Light ID"), (F, "X position"), (F, "Y position")], "Measure light amount"),
 Exp("AmbientBrightness", "Ambient brightness", "AmbientBrightness(", F, [], "Ambient light"),
 Exp("AmbientColor", "Ambient color", "AmbientColor(", I, [], "Ambient light"),
 Exp("TotalMemoryUse", "Total memory use (MB)", "TotalMemoryUse(", F, [], "Performance"),
 Exp("LightImageMemoryUse", "Light mask and projection memory use (MB)", "LightImageMemoryUse(", F, [], "Performance"),
 Exp("ProcessingTimePerFrame", "Lumen processing time per frame (ms)", "ProcessingTimePerFrame(", F, [], "Performance"),
 Exp("LastErrorMessage", "Last error message", "LastErrorMessage$(", T, [], "Lumen debug"),
 Exp("DebugInformation", "Debug information", "DebugInformation$(", T, [], "Lumen debug"),
]

# The expression menu, laid out like the action menu ("---" separators, "(Heading)" greyed lines, (name, [...]) submenus).
EXPRESSION_MENU = [
 "---",                                     # (separators keep Lumen's expressions apart from Fusion's own entries)
 ("Lights", [
   "LastCreatedLightID", "NumberOfLights", "NumberOfLightsOnScreen",
   ("Global light effects", ["GlobalIllumination", "GlobalIlluminationReach", "GlobalIlluminationDepth", "---",
     "Bloom", "BloomBrightness", "BloomSize", "---", "DitheringSteps", "DitheringPatternSize"]),
   "---",
   ("Light properties", [
     "(Shape and position)",
     "LightShape", "LightX", "LightY", "LightReach", "LightRadiusX", "LightRadiusY", "LightConeWidth", "LightAngle",
     "---", "(Brightness and color)",
     "LightEnabled", "LightBrightness", "LightColor",
     ("Light fade", ["LightCenterFade", "LightEdgeFade"]),
     "---", "(Effects)",
     ("Light mask", ["LightMaskFrame", "LightMaskX", "LightMaskY", "LightMaskAngle", "LightMaskScaleX", "LightMaskScaleY", "---", "LightMaskSpeedX", "LightMaskSpeedY", "LightMaskTurnSpeed"]),
     ("Light projection", ["LightProjectionFrame", "LightProjectionX", "LightProjectionY", "LightProjectionAngle", "LightProjectionScaleX", "LightProjectionScaleY", "---", "LightProjectionSpeedX", "LightProjectionSpeedY", "LightProjectionTurnSpeed"]),
     ("Light effect", ["(Effects on individual lights)", "LightSoftShadow", "LightHaze", "LightHazeStreaks", "LightDustDensity", "LightArea", "LightSpill", "LightLensFlare", "LightGlow"]),
     "---", "(Walls and shadows)",
     "LightShadows", "LightDepthIntoWalls", "LightDepthFade",
   ]),
 ]),
 ("Height and layers", ["(Height / Z-axis)", "LightHeight", "ObjectHeight", "BackdropHeight", "---", "(Lumen layer)", "LightLumenLayer", "ObjectLumenLayer"]),
 ("Measure light amount", ["LightAmountAtObject", "LightAmountAtObjectByLight", "---", "LightAmountAtPosition", "LightAmountAtPositionByLight"]),
 ("Ambient light", ["AmbientBrightness", "AmbientColor"]),
 ("Performance", ["TotalMemoryUse", "LightImageMemoryUse", "ProcessingTimePerFrame"]),
 ("Lumen debug", ["(Troubleshooting)", "LastErrorMessage", "DebugInformation"]),
 "---",
]

# IDs. Fusion stores an action, condition or expression in an event by its position in these lists, so once Lumen is
# released none may be removed or moved: new ones go at the end, and old ones stay (hidden from the menu if replaced).
# Until then the lists are free to change (existing events break), and they are kept in the order of the menus (the self
# check makes sure), so the IDs count down each menu. At the first release, set RELEASED to the names of the lists as
# they are then; the self check then fails if a released entry was removed or moved.
RELEASED = None   # e.g. {"actions": [...], "conditions": [...], "expressions": [...]}

# The extension's version (Extension::Version, set by ci/assemble.py). Raise it whenever PROPERTIES change: Fusion then
# asks DarkEdif to upgrade objects placed with an older build (new properties get their defaults). Without that, a new
# property broke placed objects ("property name ... does not exist"). What stands before the properties in EDITDATA (the
# object's size) is copied by MigrateMiddle, which ci/assemble.py adds to Common.hpp.
EXT_VERSION = 7

MAX_PARAM_TEXT = 150   # parameter texts longer than this show an empty expression editor title (see selfcheck)

# Editor properties: (kind, title, info, default, extra). Kinds: heading (Fusion's "Group" property: the blue section title
# other extensions show; "Folder" would make collapsible sections, "Text" a plain row) / checkbox / slider or spin (extra = (min, max)) / color / combo (extra = items; default = an
# item's text). Adding, removing or renaming one changes DarkEdif's property
# hash, so objects placed with an older build may have to be inserted again: change these rarely, and all at once.
PROPERTIES = [
 ("heading", "Ambient light", "Light everywhere in the frame, before any light is added", None, None),
 ("slider", "Ambient brightness (percent)", "Brightness without any light (0 = pitch black, 100 = full light in the ambient color)", 10, (0, 100)),
 ("color", "Ambient color", "Tints the ambient light. White = no tint, black = no ambient light", 0xFFFFFF, None),
 ("heading", "Shadows", "What casts shadows", None, None),
 ("checkbox", "Backdrops cast shadows", "Backdrop obstacles and platforms cast shadows", True, None),
 ("checkbox", "Use exact object shapes for shadows", "Shadows follow each object's image. Off: its rectangle (slightly faster)", True, None),
 ("heading", "Performance", "Speed against sharpness", None, None),
 ("spin", "Lightmap pixel size", "Screen pixels per lighting pixel. Lower is sharper, higher is faster", 2, (1, 16)),
 ("spin", "Shadow rays per light", "Most shadow rays per light, 32 to 4095. Fewer is faster, with rougher shadows", 1024, (32, 4095)),
 ("spin", "Shadow precision (px)", "How finely walls are traced, in pixels. Lower is more exact, higher is faster. Raised on very large frames", 2, (1, 16)),
 ("checkbox", "Colored lights", "Lights tint what they light. Off: every light is white", True, None),
 ("spin", "Light calculation frame skipping", "Most frames the lighting may skip when it is slow (0 = never)", 3, (0, 10)),
 ("spin", "Light image memory limit (MB)", "Memory for masks and projections. Above it, the frames used least recently are let go", 32, (1, 1024)),
 ("heading", "Debug", "Help with finding mistakes while you test", None, None),
 ("checkbox", "Send errors to output window", "Errors show in the Output window of the Fusion 2.5+ debugger while you test. Never in a built game", True, None),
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
    return spec_menu(EXPRESSION_MENU, EXPRESSIONS, "NumberOfLights")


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
    for k, v in (("Author", AUTHOR), ("Comment", COMMENT), ("Copyright", COPYRIGHT), ("URL", URL)):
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
    j[K(j, "ConditionMenu")] = spec_menu(CONDITION_MENU, CONDITIONS, "LightExists")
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


def decl(ret, fn, params, cond=False):
    # (a condition's object parameter arrives as the object's oiList number, not an instance)
    args = ", ".join("%s p%d" % ("int" if cond and t == O else CTYPE[t], i) for i, (t, _n) in enumerate(params))
    return "%s %s(%s);" % (ret, fn, args)


def members_inc():
    L = ["// Generated by gen_ext_json.py. Included inside `class Extension`. Do not edit."]
    L += ["std::unique_ptr<LumenState> lx;",
          "void LumenInit(float ambientPercent, int ambientColor,",
          "               bool backdropObstacles, bool exactShapes,",
          "               float pixelSize, float maxRays, float shadowPrecision, bool coloredLights, float frameSkipping, float imageMemoryMB,",
          "               bool sendErrorsToOutput, int objW, int objH);",
          "REFLAG LumenHandle();", "REFLAG LumenDisplay();",
          "const TCHAR* MemoryReport();   // the memory by part, as text (crash reports, logs)",
          "// Diagnostics: not in Fusion's menus (the tests use them to force how masks and backdrops are read)",
          "void DebugShadowMask(int p0, int p1);", "void DebugShadowSource(int p0);", "void DebugBackdropMeaning(int p0);", ""]
    L += ["// Actions"] + [decl("void", a.fn, a.params) for a in ACTIONS]
    L += ["// Conditions"] + [decl("bool", c.fn, c.params, cond=True) for c in CONDITIONS]
    L += ["// Expressions"] + [decl({I: "int", F: "float", T: "const TCHAR*"}[e.ret], e.fn, e.params) for e in EXPRESSIONS]
    return "\n".join(L) + "\n"


def ctor_inc():
    L = ["// Generated by gen_ext_json.py. Included inside the Extension constructor. Do not edit."]
    L += ["LinkAction(%d, %s);" % (i, a.fn) for i, a in enumerate(ACTIONS)]
    L += ["LinkCondition(%d, %s);" % (i, c.fn) for i, c in enumerate(CONDITIONS)]
    L += ["LinkExpression(%d, %s);" % (i, e.fn) for i, e in enumerate(EXPRESSIONS)]
    L += ["LumenInit(edPtr->Props.GetPropertyNum(std::string_view(\"Ambient brightness (percent)\")),",
          "          (int)edPtr->Props.GetPropertyNum(std::string_view(\"Ambient color\")),",
          "          edPtr->Props.IsPropChecked(std::string_view(\"Backdrops cast shadows\")),",
          "          edPtr->Props.IsPropChecked(std::string_view(\"Use exact object shapes for shadows\")),",
          "          edPtr->Props.GetPropertyNum(std::string_view(\"Lightmap pixel size\")),",
          "          edPtr->Props.GetPropertyNum(std::string_view(\"Shadow rays per light\")),",
          "          edPtr->Props.GetPropertyNum(std::string_view(\"Shadow precision (px)\")),",
          "          edPtr->Props.IsPropChecked(std::string_view(\"Colored lights\")),",
          "          edPtr->Props.GetPropertyNum(std::string_view(\"Light calculation frame skipping\")),",
          "          edPtr->Props.GetPropertyNum(std::string_view(\"Light image memory limit (MB)\")),",
          "          edPtr->Props.IsPropChecked(std::string_view(\"Send errors to output window\")),",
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
            elif kind == "color": what = "color"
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
    for k, v in (("AUTHOR", AUTHOR), ("COMMENT", COMMENT), ("COPYRIGHT", COPYRIGHT), ("URL", URL), ("NAME", NAME)):
        if "'" in v or '"' in v or "\\" in v:
            errs.append("%s holds a plain quote or backslash: the SDK passes it to the compiler as a macro" % k)
    if RELEASED is not None:                      # released IDs never move: every released entry still at its place
        for key, lst in (("actions", ACTIONS), ("conditions", CONDITIONS), ("expressions", EXPRESSIONS)):
            names = [e.fn for e in lst]
            for i, fn in enumerate(RELEASED.get(key, [])):
                if i >= len(names) or names[i] != fn:
                    errs.append("released %s ID %d (%s) was removed or moved: released IDs must stay; add new ones at the end" % (key[:-1], i, fn))
                    break
    # Fusion shows a parameter's text as the title of its expression editor, and shows nothing at all when the text is
    # too long (204 characters: empty; 140: shown). Kept to MAX_PARAM_TEXT.
    for e in ACTIONS + CONDITIONS + EXPRESSIONS:
        for p in e.params:
            if len(p[1]) > MAX_PARAM_TEXT:
                errs.append("%s: parameter text is %d characters, at most %d (Fusion shows an empty title above that): %s" % (e.fn, len(p[1]), MAX_PARAM_TEXT, p[1][:60]))
    # Fusion drops a "%" that is not a placeholder (%0, %1, ... and %o in conditions) from titles and prompts: write
    # "percent" instead.
    for e in ACTIONS + CONDITIONS + EXPRESSIONS:
        if re.search(r"%(?![0-9o])", e.title) or "%" in e.label or any("%" in p[1] for p in e.params):
            errs.append("a stray %% in the texts of %s (Fusion drops it; write percent)" % e.fn)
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
        expected = list(range(len(lst)))
        if sorted(ids) != expected:
            errs.append("%s must list every ID exactly once (missing %s, repeated %s)" % (
                key, sorted(set(expected) - set(ids)), sorted({i for i in ids if ids.count(i) > 1 or i not in expected})))
        elif RELEASED is None and ids != expected:        # until the first release the IDs count down the menu
            errs.append("%s: the IDs do not follow the menu order; list the entries in %s in the order of the menu" % (key, key.replace("Menu", "S").upper()))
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
    ext = os.path.join(root, "extension")      # LumenExt.cpp and its parts (LumenExt_*.inl, included by it)
    cpp = "".join(open(os.path.join(ext, n), encoding="utf-8").read() for n in sorted(os.listdir(ext))
                  if n == "LumenExt.cpp" or (n.startswith("LumenExt_") and n.endswith(".inl")))
    defs = {}
    for m in re.finditer(r"^[\w\s\*:]+?\bExtension::(\w+)\s*\(([^)]*)\)\s*\{", cpp, re.M):
        args = [a.strip() for a in m.group(2).split(",") if a.strip() and a.strip() != "void"]
        defs[m.group(1)] = [re.sub(r"\s*\b\w+$", "", a).replace(" ", "") if a.count(" ") else a for a in args]
    norm = {I: "int", F: "float", T: "constTCHAR*", O: "RunObject*"}
    for lst in (ACTIONS, CONDITIONS, EXPRESSIONS):
        for e in lst:
            if e.fn not in defs:
                errs.append("no definition of Extension::%s in LumenExt.cpp" % e.fn); continue
            want = [("int" if lst is CONDITIONS and t == O else norm[t]) for t, _n in e.params]   # (conditions: oiList)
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
