# Lumen API reference

Generated from `extension/gen_ext_json.py`. IDs are list positions and never change once released.
Object parameters make Fusion run the action once for every selected instance of the chosen object.

## Actions

In the order of the action menu.

### Lights

#### Lights > Create or remove lights
- **Create light at position**: Create light <Light ID> at X=<X position>, Y=<Y position>, radius <Radius in pixels>, brightness <Brightness>
  - Integer: Light ID (-1 = pick a free one; LastCreatedLightID() gives it). It is on Lumen layer 0: Set light Lumen layer changes that
  - Float: X position
  - Float: Y position
  - Float: Radius in pixels
  - Float: Brightness (0 to 100)
- **Create and attach light at object**: Create light <Light ID> on <Object to attach the light to>, radius <Radius in pixels>, brightness <Brightness>, offset X=<Offset X from the object's hot spot>, Y=<Offset Y from the object's hot spot>
  - Integer: Light ID (-1 = pick a free one; LastCreatedLightID() gives it). It is on Lumen layer 0: Set light Lumen layer changes that
  - Object: Object to attach the light to
  - Float: Radius in pixels
  - Float: Brightness (0 to 100)
  - Float: Offset X from the object's hot spot
  - Float: Offset Y from the object's hot spot
- **Remove light**: Remove light <Light ID>
  - Integer: Light ID
- **Remove all lights**: Remove all lights

#### Lights > Update light
- *Shape and position*

##### Lights > Update light > Set light shape and size
- **Circle**: Set light <Light ID> to a circle, radius <Radius in pixels>
  - Integer: Light ID
  - Float: Radius in pixels
- **Ellipse**: Set light <Light ID> to an ellipse, X radius <X radius in pixels>, Y radius <Y radius in pixels>
  - Integer: Light ID
  - Float: X radius in pixels
  - Float: Y radius in pixels
- **Rectangle**: Set light <Light ID> to a rectangle, X radius <X radius in pixels>, Y radius <Y radius in pixels>
  - Integer: Light ID
  - Float: X radius in pixels (half the width)
  - Float: Y radius in pixels (half the height)
- **Cone**: Set light <Light ID> to a cone, reach <Reach in pixels>, width <Width in degrees>
  - Integer: Light ID
  - Float: Reach in pixels
  - Float: Width in degrees (1 to 360)
- **Set light position**: Set position of light <Light ID> to X=<X position>, Y=<Y position>
  - Integer: Light ID
  - Float: X position
  - Float: Y position
- **Set light rotation**: Set rotation of light <Light ID> to <Rotation in degrees for ellipses, rectangles and cones>
  - Integer: Light ID
  - Float: Rotation in degrees for ellipses, rectangles and cones (0 = right, 90 = up)
- *Brightness and color*
- **Enable / disable light**: Set light <Light ID> on: <On>
  - Integer: Light ID
  - Integer: On (1) or off (0)
- **Set light brightness**: Set brightness of light <Light ID> to <Brightness>
  - Integer: Light ID
  - Float: Brightness (0 = off, 100 = full)
- **Set light color**: Set color of light <Light ID> to R=<Red>, G=<Green>, B=<Blue>
  - Integer: Light ID
  - Integer: Red (0 to 255)
  - Integer: Green (0 to 255)
  - Integer: Blue (0 to 255)

##### Lights > Update light > Set light fade
- **Set center fade**: Set center fade of light <Light ID> to <Center fade: how the light fades from its center to its edge>
  - Integer: Light ID
  - Float: Center fade: how the light fades from its center to its edge (1 = evenly, 2 = smooth, higher = a bright core that drops off quickly)
- **Set edge fade**: Set edge fade of light <Light ID> to <Edge fade in pixels: the light's outline fades out over this distance>
  - Integer: Light ID
  - Float: Edge fade in pixels: the light's outline fades out over this distance (0 = a hard outline)
- *Effects*

##### Lights > Update light > Light mask
- **Add light mask**: Set mask <Light mask slot> of light <Light ID> to animation <Animation number>, direction <Direction> of <Active object whose animation is the mask>, <Frames per second> fps, loop <Loop>, start frame <Start frame>, quality <Image quality>
  - Integer: Light ID
  - Object: Active object whose animation is the mask (dark parts block the light)
  - Integer: Animation number (0 = Stopped, 1 = Walking, ...)
  - Integer: Direction (0 to 31)
  - Float: Frames per second
  - Integer: Loop (1 = yes, 0 = no)
  - Integer: Start frame (-1 = random)
  - Integer: Light mask slot (0 or 1: each light holds up to 2 masks, for several masks on the same light)
  - Integer: Image quality (0 = 32 x 32 pixels, 1 = 64, 2 = 128, 3 = 256, 4 = 512; higher is sharper and uses more memory)
- **Remove light mask**: Remove mask <Light mask slot> of light <Light ID>
  - Integer: Light ID
  - Integer: Light mask slot (0 or 1; -1 = both)
- **Set mask position**: Set position of mask <Light mask slot> of light <Light ID> to X <X position in pixels from the light's center>, Y <Y position in pixels from the light's center>
  - Integer: Light ID
  - Integer: Light mask slot (0 or 1: each light holds up to 2 masks, for several masks on the same light)
  - Float: X position in pixels from the light's center (0 = centered on the light, positive = to the right)
  - Float: Y position in pixels from the light's center (0 = centered on the light, positive = down)
- **Set mask rotation**: Set rotation of mask <Light mask slot> of light <Light ID> to <Angle in degrees, counter-clockwise, around the image's hot spot> degrees
  - Integer: Light ID
  - Integer: Light mask slot (0 or 1: each light holds up to 2 masks, for several masks on the same light)
  - Float: Angle in degrees, counter-clockwise, around the image's hot spot
- **Set mask scale**: Set scale of mask <Light mask slot> of light <Light ID> to X <X scale>, Y <Y scale>, tile <Tile>
  - Integer: Light ID
  - Integer: Light mask slot (0 or 1: each light holds up to 2 masks, for several masks on the same light)
  - Float: X scale (1 = the image fills the light, 2 = twice as big, 0.5 = half; smallest 0.01)
  - Float: Y scale (1 = the image fills the light; smallest 0.01)
  - Integer: Tile (0 = one image, transparent around it; 1 = the image repeats, so a scale of 0.5 gives 2 x 2 tiles)
- **Set mask motion**: Set motion of mask <Light mask slot> of light <Light ID> to X <X speed in pixels per second>, Y <Y speed in pixels per second> pixels per second, turning <Turning speed in degrees per second> degrees per second
  - Integer: Light ID
  - Integer: Light mask slot (0 or 1)
  - Float: X speed in pixels per second (0 = still, negative = to the left). Not tiled, the image can drift out of the light
  - Float: Y speed in pixels per second (0 = still, negative = up)
  - Float: Turning speed in degrees per second (0 = still, positive = counter-clockwise, negative = clockwise)

##### Lights > Update light > Light projection
- **Add light projection**: Set projection <Light projection slot> of light <Light ID> to animation <Animation number>, direction <Direction> of <Active object whose animation the light projects>, <Frames per second> fps, loop <Loop>, start frame <Start frame>, quality <Image quality>
  - Integer: Light ID
  - Object: Active object whose animation the light projects (its colours tint the light)
  - Integer: Animation number (0 = Stopped, 1 = Walking, ...)
  - Integer: Direction (0 to 31)
  - Float: Frames per second
  - Integer: Loop (1 = yes, 0 = no)
  - Integer: Start frame (-1 = random)
  - Integer: Light projection slot (0 or 1: each light holds up to 2 projections, for several projections on the same light)
  - Integer: Image quality (0 = 32 x 32 pixels, 1 = 64, 2 = 128, 3 = 256, 4 = 512; higher is sharper and uses more memory)
- **Remove light projection**: Remove projection <Light projection slot> of light <Light ID>
  - Integer: Light ID
  - Integer: Light projection slot (0 or 1; -1 = both)
- **Set projection position**: Set position of projection <Light projection slot> of light <Light ID> to X <X position in pixels from the light's center>, Y <Y position in pixels from the light's center>
  - Integer: Light ID
  - Integer: Light projection slot (0 or 1: each light holds up to 2 projections, for several projections on the same light)
  - Float: X position in pixels from the light's center (0 = centered on the light, positive = to the right)
  - Float: Y position in pixels from the light's center (0 = centered on the light, positive = down)
- **Set projection rotation**: Set rotation of projection <Light projection slot> of light <Light ID> to <Angle in degrees, counter-clockwise, around the image's hot spot> degrees
  - Integer: Light ID
  - Integer: Light projection slot (0 or 1: each light holds up to 2 projections, for several projections on the same light)
  - Float: Angle in degrees, counter-clockwise, around the image's hot spot
- **Set projection scale**: Set scale of projection <Light projection slot> of light <Light ID> to X <X scale>, Y <Y scale>, tile <Tile>
  - Integer: Light ID
  - Integer: Light projection slot (0 or 1: each light holds up to 2 projections, for several projections on the same light)
  - Float: X scale (1 = the image fills the light, 2 = twice as big, 0.5 = half; smallest 0.01)
  - Float: Y scale (1 = the image fills the light; smallest 0.01)
  - Integer: Tile (0 = one image, transparent around it; 1 = the image repeats, so a scale of 0.5 gives 2 x 2 tiles)
- **Set projection motion**: Set motion of projection <Light projection slot> of light <Light ID> to X <X speed in pixels per second>, Y <Y speed in pixels per second> pixels per second, turning <Turning speed in degrees per second> degrees per second
  - Integer: Light ID
  - Integer: Light projection slot (0 or 1)
  - Float: X speed in pixels per second (0 = still, negative = to the left). Not tiled, the image can drift out of the light
  - Float: Y speed in pixels per second (0 = still, negative = up)
  - Float: Turning speed in degrees per second (0 = still, positive = counter-clockwise, negative = clockwise)

##### Lights > Update light > Light effect
- *Effects on individual lights*
- **Soft shadow (DX11)**: Set soft shadow of light <Light ID> to <Soft shadow: the light's size in pixels>
  - Integer: Light ID
  - Float: Soft shadow: the light's size in pixels (0 = hard, up to 255); softer further from the wall. Direct3D 11 only
- **Haze (DX11)**: Set haze of light <Light ID> to <Haze>, streaks <Streaks in percent> percent
  - Integer: Light ID
  - Float: Haze (0 to 100): a veil of the light's colour over what it lights, like light in dusty or foggy air; shadows stay clear. Direct3D 11 only
  - Float: Streaks in percent (0 = an even veil): rays of thicker and thinner haze round the light, slowly drifting
- **Dust particles (DX11)**: Set dust of light <Light ID> to <Density: particles per 100 x 100 pixels> per 100x100 px, size <Smallest size in pixels> to <Largest size in pixels> px, speed <Slowest speed in pixels per second> to <Fastest speed in pixels per second> px/s, direction <Drift direction in degrees>, brightness <Brightness in percent of the light> percent
  - Integer: Light ID
  - Float: Density: particles per 100 x 100 pixels (0 = no dust, up to 100). Lit only where the light reaches. Direct3D 11 only
  - Float: Smallest size in pixels (the same whatever the light's size)
  - Float: Largest size in pixels (each particle gets a size between the two)
  - Float: Slowest speed in pixels per second
  - Float: Fastest speed in pixels per second (the particles drift in three layers, from slowest to fastest)
  - Float: Drift direction in degrees (0 = right, 90 = up); -1 = no drift, the particles float about where they are
  - Float: Brightness in percent of the light (0 to 100)
- **Area light (DX11)**: Set area light of light <Light ID> to <Area light in percent of the light's brightness> percent, fade <Fade in seconds when the lit space changes, e.g. a door opens> s, casts shadows <Casts shadows>, hide lights not in fill <Hide lights not in fill>
  - Integer: Light ID
  - Float: Area light in percent of the light's brightness (0 = off): fills the whole enclosed space the light is in
  - Float: Fade in seconds when the lit space changes, e.g. a door opens (0 = at once)
  - Integer: Casts shadows (1 = the fill plus the light itself, with its shape and shadows; 0 = only the even fill)
  - Integer: Hide lights not in fill (1 = everything outside the fill is dark: other lights, spill and bounced light; 0 = shown)
- **Light spill (DX11)**: Set light spill of light <Light ID> to <Light spill in percent of the light's brightness> percent
  - Integer: Light ID
  - Float: Light spill in percent of the light's brightness (0 = off): fills the open space within the light's radius, round corners too
- *Walls and shadows*
- **Set light depth into walls**: Set depth into walls of light <Light ID> to <Depth into walls in pixels: how deep the light reaches into walls, lighting their side facing it>
  - Integer: Light ID
  - Float: Depth into walls in pixels: how deep the light reaches into walls, lighting their side facing it (0 = none)

#### Lights > Global light effects
- **Set global illumination (DX11)**: Set global illumination to <Strength in percent: brightness of the bounced light compared with the light hitting the walls> percent, reach <Reach in pixels: how far the bounced light travels> px, depth into walls <Depth into walls in pixels: how deep the bounced light goes into walls>
  - Float: Strength in percent: brightness of the bounced light compared with the light hitting the walls (0 = off, 100 = as bright)
  - Float: Reach in pixels: how far the bounced light travels (16 to 2048, 160 = default)
  - Float: Depth into walls in pixels: how deep the bounced light goes into walls (-1 = as deep as the lights)

#### Lights > Attach or detach lights
- **Attach light to object**: Attach light <Light ID> to <Object to follow>, offset X=<Offset X from the object's hot spot>, Y=<Offset Y from the object's hot spot>
  - Integer: Light ID
  - Object: Object to follow
  - Float: Offset X from the object's hot spot
  - Float: Offset Y from the object's hot spot
- **Detach light from object**: Detach light <Light ID> from its object
  - Integer: Light ID

### Shadows

#### Shadows > Add shadow casting objects
- **Add shadow at active object**: Add shadow at <Object that casts shadows>
  - Object: Object that casts shadows (an Active, or another extension's object such as a tile map). Lumen layer 0: Set active object Lumen layer changes that
- **Add shadow at custom rectangle**: Add shadow at custom rectangle X=<X position>, Y=<Y position>, <Width> x <Height>, Lumen layer <Lumen layer>
  - Integer: X position (left edge)
  - Integer: Y position (top edge)
  - Integer: Width
  - Integer: Height
  - Integer: Lumen layer (lights and objects on the same Lumen layer interact: the objects cast shadows from those lights)

##### Shadows > Add shadow casting objects > Add shadow at backdrops
- **Set shadows on backdrop obstacles**: Set shadows on backdrop obstacles: <On>, Lumen layer <Lumen layer whose lights they block>
  - Integer: On (1) or off (0): backdrops whose obstacle type is Obstacle cast shadows
  - Integer: Lumen layer whose lights they block (-1 = every Lumen layer)
- **Set shadows on backdrop platforms**: Set shadows on backdrop platforms: <On>
  - Integer: On (1) or off (0): backdrops whose obstacle type is Platform cast shadows too
- **Set Fusion layer of backdrop shadows**: Set Fusion layer of backdrop shadows to <Fusion layer whose backdrops cast shadows>
  - Integer: Fusion layer whose backdrops cast shadows (0 = every layer that scrolls with the frame; a parallax layer is read only when picked by number)
- **Refresh shadows on backdrops**: Refresh shadows on backdrops

#### Shadows > Remove shadow casting objects
- **Remove shadow at active object**: Remove shadow at <Object that stops casting shadows>
  - Object: Object that stops casting shadows
- **Remove shadow at custom rectangle**: Remove shadow at custom rectangle X=<X position>, Y=<Y position>, <Width> x <Height>
  - Integer: X position (left edge, as when it was added)
  - Integer: Y position (top edge)
  - Integer: Width
  - Integer: Height
- **Remove shadows at all active objects**: Remove shadows at all active objects
- **Remove shadows at all custom rectangles**: Remove shadows at all custom rectangles on Lumen layer <Lumen layer>
  - Integer: Lumen layer (-1 = every Lumen layer)

#### Shadows > Shadow settings
- **Use exact object shapes for shadows**: Use exact object shapes for shadows: <1 = shadows follow each object's image>
  - Integer: 1 = shadows follow each object's image (its transparent parts let light through), 0 = each object's rectangle (slightly faster)

### Height and layers
- *Height / Z-axis*
- **Set object height**: Set height of <Object that casts shadows> to <Object height in pixels>
  - Object: Object that casts shadows (it can be set before the object is added as a shadow)
  - Float: Object height in pixels (0 = full height). Lights higher than it shine over it: its shadow gets shorter
- **Set light height**: Set height of light <Light ID> to <Light height in pixels>
  - Integer: Light ID
  - Float: Light height in pixels (0 = none). Only objects and backdrops given a lower height cast shorter shadows from it
- **Set backdrop height**: Set height of all backdrops to <Height in pixels of all backdrops>
  - Float: Height in pixels of all backdrops (0 = full height). Lights higher than that shine over them
- *Lumen layer*
- **Set light Lumen layer**: Set Lumen layer of light <Light ID> to <Lumen layer>
  - Integer: Light ID
  - Integer: Lumen layer (lights and objects on the same Lumen layer interact: the objects cast shadows from those lights)
- **Set active object Lumen layer**: Set Lumen layer of <Object> to <Lumen layer>
  - Object: Object (it casts shadows from now on)
  - Integer: Lumen layer (lights and objects on the same Lumen layer interact: the objects cast shadows from those lights)

### Ambient light
- **Set ambient brightness**: Set ambient brightness to <Ambient brightness>
  - Float: Ambient brightness (0 = pitch black, 100 = no darkness at all)
- **Set ambient color**: Set ambient color to R=<Red>, G=<Green>, B=<Blue>
  - Integer: Red (0 to 255) of the darkness
  - Integer: Green (0 to 255) of the darkness
  - Integer: Blue (0 to 255) of the darkness

### Performance
- **Set lightmap pixel size**: Set lightmap pixel size to <Lightmap pixel size: screen pixels per lighting pixel>
  - Integer: Lightmap pixel size: screen pixels per lighting pixel (1 = sharpest and slowest, 2 = balanced, 4 or more = faster and softer; up to 16)
- **Set shadow rays per light**: Set shadow rays per light to <Most shadow rays per light>
  - Integer: Most shadow rays per light (32 to 4096, 1024 = default; more = smoother shadow edges far from big lights)
- **Set shadow precision**: Set shadow precision to <Shadow precision in pixels: how finely walls are traced>
  - Integer: Shadow precision in pixels: how finely walls are traced (1 = pixel by pixel, 2 = balanced, up to 16; walls are read again)
- **Set colored lights**: Set colored lights: <On>
  - Integer: On (1) or off (0). Off: every light is white, which makes updating the lighting several times cheaper
- **Set light calculation frame skipping**: Set light calculation frame skipping to <Most frames the lighting may skip after an expensive update>
  - Integer: Most frames the lighting may skip after an expensive update (0 = never, 3 = default; higher = smoother frame rate, moving lights trail more)
- **Set maximum lightmap updates per second**: Set maximum lightmap updates per second to <Most lightmap updates per second>
  - Integer: Most lightmap updates per second (0 = no limit). Only for Direct3D 8/9 and Standard display modes; no effect in Direct3D 11
- **Set light image memory limit**: Set light image memory limit to <Memory for light images> MB
  - Float: Memory for light images (masks and projections) in MB. The images used least recently are let go above it (images in use are kept)

### Light debug
- **Debug: render options**: Debug: method <Method>, shade levels <Shade levels>, invert blend <Invert blend direction>, transparent <Transparent flag of the blit>, copy-alpha <Copy-alpha blit flag>, smooth <Anti-alias>
  - Integer: Method (-1 = automatic, 0 = alpha lock, 1 = alpha surface, 2 = rectangles, 4 = direct, 5 = GPU)
  - Integer: Shade levels (4 to 64; rectangles method)
  - Integer: Invert blend direction (1/0, rectangles method)
  - Integer: Transparent flag of the blit (-1 = method default, 0, 1)
  - Integer: Copy-alpha blit flag (-1 = method default, 0, 1)
  - Integer: Anti-alias (smooth) blit flag (-1 = method default, 0, 1)
- **Debug: show blend test pattern**: Debug: show blend test pattern <On>
  - Integer: On (1) or off (0)
- **Debug: shadow mask bit layout**: Debug: shadow mask bit layout <Layout>, invert <Invert>
  - Integer: Layout (0 = measure, 1 = low bit first, 2 = high bit of 16-bit word, 3 = high bit of byte)
  - Integer: Invert (1/0, ignored when measuring)
- **Debug: shadow shape source**: Debug: read shadow shapes from <Source>
  - Integer: Source (0 = copy + collision mask, 1 = copy + alpha plane, 2 = image bank's own mask)
- **Debug: backdrop test meaning**: Debug: Fusion's backdrop test answers TRUE for <Meaning>
  - Integer: Meaning (0 = detect, 1 = obstacle, 2 = free space)
- **Debug: GPU premultiplied alpha (DX11)**: Debug: GPU method writes premultiplied colour <Premultiplied>
  - Integer: Premultiplied (1) or not (0)
- **Debug: GPU ray casting (DX11)**: Debug: graphics card casts the shadow rays <1 = the graphics card casts them>
  - Integer: 1 = the graphics card casts them (default), 0 = the processor does
- **Debug: Standard mode drawing**: Debug: Standard display mode drawing <0 = Fusion blit with a full redraw every frame>
  - Integer: 0 = Fusion blit with a full redraw every frame (default), 1 = experimental: Lumen blends into the frame (faster, shows glitches)
- **Debug: scene color check (DX11)**: Debug: scene color check <On>
  - Integer: On (1) or off (0): once a second DebugInfo shows what Fusion's screen holds when Lumen draws (size, colours at 5 points)
- **Debug: crash now**: Debug: crash now (tests Create crash report)
- **Create crash report**: Create crash report at <Report file path>
  - Text: Report file path (e.g. Appdir$ + "lumen-crash.txt"). Written only at a crash, with a .dmp of the same name
- **Create log file**: Create log file at <File path of the log>
  - Text: File path of the log (e.g. Appdir$ + "lumen-log.txt"). Written once, now: Lumen's state, recent steps and warnings

## Conditions

- **On light created** (trigger): %o : On light created
- **Light exists**: %o : Light <Light ID> exists
- **Light is inside an obstacle**: %o : Light <Light ID> is inside an obstacle
- **Active object is lit (all lights)**: %o : <Object> is lit at least <Light level at least, 0 to 100 percent> (where: <Where to check>)
- **Active object is lit (single light)**: %o : <Object> is lit at least <Light level at least, 0 to 100 percent, from this light alone> by light <Light ID> (where: <Where to check>)
- **Point is lit (all lights)**: %o : Point (<X position>, <Y position>) is lit at least <Light level at least, 0 to 100 percent>
- **Point is lit (single light)**: %o : Point (<X position>, <Y position>) is lit at least <Light level at least, 0 to 100 percent, from this light alone> by light <Light ID>

## Expressions

- **Number of lights**: `NumberOfLights()` returns Integer
- **ID of the last created light**: `LastCreatedLightID()` returns Integer
- **X position**: `LightX(Light ID)` returns Float
- **Y position**: `LightY(Light ID)` returns Float
- **Reach (radius of circles, reach of cones)**: `LightReach(Light ID)` returns Float
- **Brightness**: `LightBrightness(Light ID)` returns Float
- **Ambient brightness**: `AmbientLevel()` returns Float
- **Debug information**: `DebugInfo$()` returns Text
- **Last error message**: `LastError$()` returns Text
- **Ambient color**: `AmbientColor()` returns Integer
- **Color**: `LightColor(Light ID)` returns Integer
- **Render method**: `RenderMethod$()` returns Text
- **Number of lights on screen**: `NumberOfLightsOnScreen()` returns Integer
- **Shape**: `LightShape$(Light ID)` returns Text
- **Rotation**: `LightRotation(Light ID)` returns Float
- **X radius**: `LightRadiusX(Light ID)` returns Float
- **Y radius**: `LightRadiusY(Light ID)` returns Float
- **Cone width**: `LightConeWidth(Light ID)` returns Float
- **Edge fade**: `LightEdgeFade(Light ID)` returns Float
- **Mask frame**: `LightMaskFrame(Light ID, Light mask slot)` returns Integer
- **Projection frame**: `LightProjectionFrame(Light ID, Light projection slot)` returns Integer
- **Center fade**: `LightCenterFade(Light ID)` returns Float
- **Enabled**: `LightEnabled(Light ID)` returns Integer
- **Depth into walls**: `LightDepthIntoWalls(Light ID)` returns Float
- **Lumen layer**: `LightLumenLayer(Light ID)` returns Integer
- **Total memory use (MB)**: `MemoryUse()` returns Float
- **Soft shadow**: `LightSoftShadow(Light ID)` returns Float
- **Haze**: `LightHaze(Light ID)` returns Float
- **Global illumination**: `GlobalIllumination()` returns Float
- **Global illumination reach**: `GlobalIlluminationReach()` returns Float
- **Global illumination depth into walls**: `GlobalIlluminationDepth()` returns Float
- **Area light**: `LightArea(Light ID)` returns Float
- **Light spill**: `LightSpill(Light ID)` returns Float
- **Light level at position (all lights)**: `LightLevelAt(X position, Y position)` returns Float
- **Light level at position (single light)**: `LightLevelFromLight(Light ID, X position, Y position)` returns Float
- **Light level at object (all lights)**: `LightLevelAtObject(Fixed value of the object, Where to check)` returns Float
- **Light level at object (single light)**: `LightLevelAtObjectFromLight(Light ID, Fixed value of the object, Where to check)` returns Float
- **Mask position X (pixels from the light's center)**: `LightMaskX(Light ID, Light mask slot)` returns Float
- **Mask position Y (pixels from the light's center)**: `LightMaskY(Light ID, Light mask slot)` returns Float
- **Mask angle (degrees)**: `LightMaskAngle(Light ID, Light mask slot)` returns Float
- **Mask scale X**: `LightMaskScaleX(Light ID, Light mask slot)` returns Float
- **Mask scale Y**: `LightMaskScaleY(Light ID, Light mask slot)` returns Float
- **Projection position X (pixels from the light's center)**: `LightProjectionX(Light ID, Light projection slot)` returns Float
- **Projection position Y (pixels from the light's center)**: `LightProjectionY(Light ID, Light projection slot)` returns Float
- **Projection angle (degrees)**: `LightProjectionAngle(Light ID, Light projection slot)` returns Float
- **Projection scale X**: `LightProjectionScaleX(Light ID, Light projection slot)` returns Float
- **Projection scale Y**: `LightProjectionScaleY(Light ID, Light projection slot)` returns Float
- **Light height**: `LightHeight(Light ID)` returns Float
- **Object height**: `ObjectHeight(Fixed value of the object)` returns Float
- **Backdrop height**: `BackdropHeight()` returns Float
- **Mask speed X (pixels per second)**: `LightMaskSpeedX(Light ID, Light mask slot)` returns Float
- **Mask speed Y (pixels per second)**: `LightMaskSpeedY(Light ID, Light mask slot)` returns Float
- **Mask turning speed (degrees per second)**: `LightMaskTurnSpeed(Light ID, Light mask slot)` returns Float
- **Projection speed X (pixels per second)**: `LightProjectionSpeedX(Light ID, Light projection slot)` returns Float
- **Projection speed Y (pixels per second)**: `LightProjectionSpeedY(Light ID, Light projection slot)` returns Float
- **Projection turning speed (degrees per second)**: `LightProjectionTurnSpeed(Light ID, Light projection slot)` returns Float
- **Object Lumen layer**: `ObjectLumenLayer(Fixed value of the object)` returns Integer
- **Light mask and projection memory use (MB)**: `MemoryUseLightImages()` returns Float
- **Lumen processing time per frame (ms)**: `ProcessingTime()` returns Float
- **Haze streaks**: `LightHazeStreaks(Light ID)` returns Float
- **Dust density**: `LightDustDensity(Light ID)` returns Float

## Editor properties

- **Ambient light** (heading): Light everywhere in the frame, before any light is added
  - **Ambient brightness (%)** (slider 0 to 100): Base brightness of the scene without light sources (0 = pitch black, 100 = fully lit) (default: 10)
  - **Ambient color** (colour): Tints the shadows and dark areas of the scene with a color (default: 0)
- **Shadows** (heading): What casts shadows
  - **Backdrops cast shadows** (checkbox): Enables shadows for backdrop obstacles and platforms (default: True)
  - **Use exact object shapes for shadows** (checkbox): Casts shadows from each object's visible shape. Off: its bounding box casts the shadow (slightly faster) (default: True)
- **Performance** (heading): Speed against sharpness
  - **Lightmap pixel size** (number 1 to 16): Sets lighting resolution (screen pixels per lightmap pixel). Lower is sharper; higher is pixelated and much faster (default: 2)
  - **Shadow rays per light** (number 32 to 4096): Max shadow rays per light. Lower is faster, but causes choppy shadow rotation and light leaks through walls (default: 1024)
  - **Shadow precision (px)** (number 1 to 16): Sets the grid resolution for shadows. Lower values hug walls tightly (1 = pixel-by-pixel). Higher values run faster and save memory, but may offset shadows slightly. Automatically scales up on large maps for the grid to stay under 64 MB. (default: 2)
  - **Colored lights** (checkbox): Allows lights to tint surfaces with their color. When off, all lights render white, making moving lights several times faster (default: True)
  - **Light calculation frame skipping** (number 0 to 10): Speeds up lighting updates by skipping up to this many frames between recalculations. Only triggers when updates run slow; moving lights may trail slightly behind. (0 = never skip) (default: 3)
- **Global light settings** (heading): Light effects on the whole scene
  - **Global illumination (DX11)** (checkbox): Light bounces off walls into the space around them (Direct3D 11 only). You can change the strength, reach and depth into walls in the event editor (default: False)
  - **Light image memory limit (MB)** (number 1 to 1024): Memory for light images (masks and projections). Each animation frame is one image; by quality one takes about 6 KB (0), 22 KB (1), 87 KB (2), 350 KB (3) or 1.4 MB (4), so 32 MB holds about 370 frames at quality 2, 90 at quality 3 or 22 at quality 4. Above it the images used least recently are let go and read again when needed; images in use are always kept (default: 32)
