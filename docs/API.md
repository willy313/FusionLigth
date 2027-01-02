# Lumen API reference

Generated from `extension/gen_ext_json.py`. IDs are list positions and never change once released.
Object parameters make Fusion run the action once for every selected instance of the chosen object.

## Actions

In the order of the action menu.

### Lights

#### Lights > Create or remove lights
- **Create light at position**: Create light <Light ID> at X=<X position>, Y=<Y position>, radius <Radius in pixels>, brightness <Brightness in percent>
  - Integer: Light ID (-1 = a new ID; LastCreatedLightID gives it)
  - Float: X position
  - Float: Y position
  - Float: Radius in pixels
  - Float: Brightness in percent (0 to 100)
- **Create and attach light at object**: Create light <Light ID> on <Object to attach the light to>, radius <Radius in pixels>, brightness <Brightness in percent>, offset X=<Offset X from the object's hot spot>, Y=<Offset Y from the object's hot spot>
  - Integer: Light ID (-1 = a new ID; LastCreatedLightID gives it)
  - Object: Object to attach the light to
  - Float: Radius in pixels
  - Float: Brightness in percent (0 to 100)
  - Float: Offset X from the object's hot spot
  - Float: Offset Y from the object's hot spot
- **Create emissive light at object**: Create emissive light <Light ID> on <Object that gives off the light>, radius <Radius in pixels, from the edge of the object's shape>, brightness <Brightness in percent>, glow <Glow in percent: how bright the object itself shows> percent, color mode <Color mode>
  - Integer: Light ID (-1 = a new ID; LastCreatedLightID gives it)
  - Object: Object that gives off the light (its image, or the collision mask of another extension)
  - Float: Radius in pixels, from the edge of the object's shape
  - Float: Brightness in percent (0 to 100)
  - Float: Glow in percent: how bright the object itself shows (0 to 100)
  - Integer: Color mode (0 = average color, 1 = each part its own color, 2 = white)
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
- **Set light angle**: Set angle of light <Light ID> to <Angle in degrees>
  - Integer: Light ID
  - Float: Angle in degrees (0 = right, 90 = up)
- *Brightness and color*
- **Enable / disable light**: Set light <Light ID> on: <On or off>
  - Integer: Light ID
  - Integer: On or off (1 = on, 0 = off)
- **Set light brightness**: Set brightness of light <Light ID> to <Brightness in percent>
  - Integer: Light ID
  - Float: Brightness in percent (0 = off, 100 = full)
- **Set light color**: Set color of light <Light ID> to R=<Red>, G=<Green>, B=<Blue>
  - Integer: Light ID
  - Integer: Red (0 to 255)
  - Integer: Green (0 to 255)
  - Integer: Blue (0 to 255)

##### Lights > Update light > Set light fade
- **Set center fade**: Set center fade of light <Light ID> to <Center fade>
  - Integer: Light ID
  - Float: Center fade (1 = even, 2 = smooth, higher = a bright core)
- **Set edge fade**: Set edge fade of light <Light ID> to <Edge fade in pixels>
  - Integer: Light ID
  - Float: Edge fade in pixels (0 = a hard outline)
- *Effects*

##### Lights > Update light > Light mask
- **Add light mask**: Set mask <Mask slot> of light <Light ID> to animation <Animation number>, direction <Direction> of <Active object whose animation is the mask>, <Frames per second> fps, loop <Loop>, start frame <Start frame>, quality <Image quality>
  - Integer: Light ID
  - Object: Active object whose animation is the mask (dark parts block light)
  - Integer: Animation number (0 = Stopped, 1 = Walking, ...)
  - Integer: Direction (0 to 31)
  - Float: Frames per second
  - Integer: Loop (1 = on, 0 = off)
  - Integer: Start frame (-1 = random)
  - Integer: Mask slot (0 or 1)
  - Integer: Image quality (0 = 32 x 32 pixels, 1 = 64, 2 = 128, 3 = 256, 4 = 512; higher uses more memory)
- **Remove light mask**: Remove mask <Mask slot> of light <Light ID>
  - Integer: Light ID
  - Integer: Mask slot (0 or 1; -1 = both)
- **Set mask position**: Set position of mask <Mask slot> of light <Light ID> to X <X offset in pixels from the light's center>, Y <Y offset in pixels from the light's center>
  - Integer: Light ID
  - Integer: Mask slot (0 or 1)
  - Float: X offset in pixels from the light's center (positive = right)
  - Float: Y offset in pixels from the light's center (positive = down)
- **Set mask angle**: Set angle of mask <Mask slot> of light <Light ID> to <Angle in degrees> degrees
  - Integer: Light ID
  - Integer: Mask slot (0 or 1)
  - Float: Angle in degrees (counter-clockwise)
- **Set mask scale**: Set scale of mask <Mask slot> of light <Light ID> to X <X scale>, Y <Y scale>
  - Integer: Light ID
  - Integer: Mask slot (0 or 1)
  - Float: X scale (1 = fills the light, 2 = twice as big, 0.5 = half)
  - Float: Y scale (1 = fills the light)
- **Set mask motion**: Set motion of mask <Mask slot> of light <Light ID> to X <X speed in pixels per second>, Y <Y speed in pixels per second> pixels per second, turning <Turning speed in degrees per second> degrees per second
  - Integer: Light ID
  - Integer: Mask slot (0 or 1)
  - Float: X speed in pixels per second (negative = left)
  - Float: Y speed in pixels per second (negative = up)
  - Float: Turning speed in degrees per second (positive = counter-clockwise)
- **Set mask tiling**: Set tiling of mask <Mask slot> of light <Light ID> to <Tiling>
  - Integer: Light ID
  - Integer: Mask slot (0 or 1)
  - Integer: Tiling (1 = the image repeats, as it does by default; 0 = one image, plain light around it)

##### Lights > Update light > Light projection
- **Add light projection**: Set projection <Projection slot> of light <Light ID> to animation <Animation number>, direction <Direction> of <Active object whose animation is projected>, <Frames per second> fps, loop <Loop>, start frame <Start frame>, quality <Image quality>
  - Integer: Light ID
  - Object: Active object whose animation is projected (its colors tint the light)
  - Integer: Animation number (0 = Stopped, 1 = Walking, ...)
  - Integer: Direction (0 to 31)
  - Float: Frames per second
  - Integer: Loop (1 = on, 0 = off)
  - Integer: Start frame (-1 = random)
  - Integer: Projection slot (0 or 1)
  - Integer: Image quality (0 = 32 x 32 pixels, 1 = 64, 2 = 128, 3 = 256, 4 = 512; higher uses more memory)
- **Remove light projection**: Remove projection <Projection slot> of light <Light ID>
  - Integer: Light ID
  - Integer: Projection slot (0 or 1; -1 = both)
- **Set projection position**: Set position of projection <Projection slot> of light <Light ID> to X <X offset in pixels from the light's center>, Y <Y offset in pixels from the light's center>
  - Integer: Light ID
  - Integer: Projection slot (0 or 1)
  - Float: X offset in pixels from the light's center (positive = right)
  - Float: Y offset in pixels from the light's center (positive = down)
- **Set projection angle**: Set angle of projection <Projection slot> of light <Light ID> to <Angle in degrees> degrees
  - Integer: Light ID
  - Integer: Projection slot (0 or 1)
  - Float: Angle in degrees (counter-clockwise)
- **Set projection scale**: Set scale of projection <Projection slot> of light <Light ID> to X <X scale>, Y <Y scale>
  - Integer: Light ID
  - Integer: Projection slot (0 or 1)
  - Float: X scale (1 = fills the light, 2 = twice as big, 0.5 = half)
  - Float: Y scale (1 = fills the light)
- **Set projection motion**: Set motion of projection <Projection slot> of light <Light ID> to X <X speed in pixels per second>, Y <Y speed in pixels per second> pixels per second, turning <Turning speed in degrees per second> degrees per second
  - Integer: Light ID
  - Integer: Projection slot (0 or 1)
  - Float: X speed in pixels per second (negative = left)
  - Float: Y speed in pixels per second (negative = up)
  - Float: Turning speed in degrees per second (positive = counter-clockwise)
- **Set projection tiling**: Set tiling of projection <Projection slot> of light <Light ID> to <Tiling>
  - Integer: Light ID
  - Integer: Projection slot (0 or 1)
  - Integer: Tiling (1 = the image repeats, as it does by default; 0 = one image, plain light around it)

##### Lights > Update light > Light effect
- *Effects on individual lights*
- **Soft shadow**: Set soft shadow of light <Light ID> to <Soft shadow: the light's size in pixels>
  - Integer: Light ID
  - Float: Soft shadow: the light's size in pixels (0 = hard, up to 255)
- **Haze**: Set haze of light <Light ID> to <Haze in percent>, streaks <Streaks in percent> percent
  - Integer: Light ID
  - Float: Haze in percent (0 = none): a veil of light, like light in dusty air
  - Float: Streaks in percent (0 = an even veil)
- **Dust particles**: Set dust of light <Light ID> to <Particles per 100 x 100 pixels> per 100x100 px, size <Smallest size in pixels> to <Largest size in pixels> px, speed <Slowest speed in pixels per second> to <Fastest speed in pixels per second> px/s, direction <Drift direction in degrees>, brightness <Brightness in percent of the light> percent
  - Integer: Light ID
  - Float: Particles per 100 x 100 pixels (0 = no dust, up to 100)
  - Float: Smallest size in pixels
  - Float: Largest size in pixels
  - Float: Slowest speed in pixels per second
  - Float: Fastest speed in pixels per second
  - Float: Drift direction in degrees (0 = right, 90 = up, -1 = no drift)
  - Float: Brightness in percent of the light (0 to 100)
- **Area light**: Set area light of light <Light ID> to <Area light in percent of the brightness> percent, fade <Fade in seconds when the room changes, e.g. a door opens> s, hide lights not in fill <Hide lights not in fill>
  - Integer: Light ID
  - Float: Area light in percent of the brightness (0 = off): fills the whole room. For only the fill, set the light's radius to 0
  - Float: Fade in seconds when the room changes, e.g. a door opens (0 = at once)
  - Integer: Hide lights not in fill (1 = on: all outside the fill is dark, 0 = off)
- **Light spill**: Set light spill of light <Light ID> to <Light spill in percent of the brightness> percent
  - Integer: Light ID
  - Float: Light spill in percent of the brightness (0 = off): fills open space in reach, round corners too
- **Lens flare**: Set lens flare of light <Light ID> to <Strength in percent> percent, size <Size of the glare in pixels> px, star points <Star points>
  - Integer: Light ID
  - Float: Strength in percent (0 = off): a glare, a star and ghosts
  - Float: Size of the glare in pixels (4 to 2048; 64 = default)
  - Integer: Star points (0 = no star, up to 16; 6 = default)
- *Walls and shadows*
- **Set light shadows**: Set shadows of light <Light ID> to <Shadows>
  - Integer: Light ID
  - Integer: Shadows (0 = off: shines through walls, 1 = on, 2 = walls only: walls stay dark but cast no shadow)
- **Set light depth into walls**: Set depth into walls of light <Light ID> to <Depth into walls in pixels: how far it lights the wall faces>, fade <Fade in pixels: the last part of that depth fades to dark>
  - Integer: Light ID
  - Float: Depth into walls in pixels: how far it lights the wall faces (0 = none, up to 256)
  - Float: Fade in pixels: the last part of that depth fades to dark (0 = a sharp edge, the depth or more = from the surface)

#### Lights > Global light effects
- **Set global illumination**: Set global illumination to <Strength in percent of the light hitting walls> percent, reach <Reach in pixels> px, depth into walls <Depth into walls in pixels>
  - Float: Strength in percent of the light hitting walls (0 = off, 100 = as bright)
  - Float: Reach in pixels (16 to 2048; 0 = 160)
  - Float: Depth into walls in pixels (-1 = the same as the lights)
- **Set bloom**: Set bloom to <Strength in percent> percent, from brightness <Brightness from which the picture glows, in percent>, size <Size of the glow in pixels>
  - Float: Strength in percent (0 = off, 100 = normal, up to 500)
  - Float: Brightness from which the picture glows, in percent (0 = everything, 70 = bright parts, 100 = almost nothing)
  - Float: Size of the glow in pixels (8 to 256; 64 = default)
- **Set dithering**: Set dithering to <Brightness steps between dark and fully lit> steps, pattern size <Size of a dot in pixels>
  - Integer: Brightness steps between dark and fully lit (0 = off, up to 32; fewer = more retro)
  - Integer: Size of a dot in pixels (1 to 16): the pixel size of your graphics fits best. 1 is the slowest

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
- **Add shadow at object**: Add shadow at <Object that casts shadows>
  - Object: Object that casts shadows (an Active, or another extension's object such as a tile map)
- **Add shadow at custom rectangle**: Add shadow at custom rectangle X=<X position>, Y=<Y position>, <Width> x <Height>, Lumen layer <Lumen layer>
  - Integer: X position (left edge)
  - Integer: Y position (top edge)
  - Integer: Width
  - Integer: Height
  - Integer: Lumen layer

##### Shadows > Add shadow casting objects > Add shadow at backdrops
- **Set shadows on backdrop obstacles**: Set shadows on backdrop obstacles: <Shadows on backdrop obstacles>, Lumen layer <Lumen layer>
  - Integer: Shadows on backdrop obstacles (1 = on, 0 = off)
  - Integer: Lumen layer (-1 = all)
- **Set shadows on backdrop platforms**: Set shadows on backdrop platforms: <Shadows on backdrop platforms>
  - Integer: Shadows on backdrop platforms (1 = on, 0 = off)
- **Set Fusion layer of backdrop shadows**: Set Fusion layer of backdrop shadows to <Fusion layer whose backdrops cast shadows>
  - Integer: Fusion layer whose backdrops cast shadows (0 = all layers that scroll with the frame)
- **Refresh shadows on backdrops**: Refresh shadows on backdrops

#### Shadows > Remove shadow casting objects
- **Remove shadow at object**: Remove shadow at <Object that stops casting shadows>
  - Object: Object that stops casting shadows
- **Remove shadow at custom rectangle**: Remove shadow at custom rectangle X=<X position>, Y=<Y position>, <Width> x <Height>
  - Integer: X position (left edge)
  - Integer: Y position (top edge)
  - Integer: Width
  - Integer: Height
- **Remove shadows at all objects**: Remove shadows at all objects
- **Remove shadows at all custom rectangles**: Remove shadows at all custom rectangles on Lumen layer <Lumen layer>
  - Integer: Lumen layer (-1 = all)

#### Shadows > Shadow settings
- **Use exact object shapes for shadows**: Use exact object shapes for shadows: <Exact shapes>
  - Integer: Exact shapes (1 = on, 0 = off: rectangles, slightly faster)

### Height and layers
- *Height / Z-axis*
- **Set object height**: Set height of <Object> to <Height in pixels>
  - Object: Object
  - Float: Height in pixels (0 = full height). Higher lights cast shorter shadows from it
- **Set light height**: Set height of light <Light ID> to <Height in pixels>
  - Integer: Light ID
  - Float: Height in pixels (0 = none). Lower objects cast shorter shadows from it
- **Set backdrop height**: Set height of all backdrops to <Height in pixels>
  - Float: Height in pixels (0 = full height). Higher lights shine over them
- *Lumen layer*
- **Set light Lumen layer**: Set Lumen layer of light <Light ID> to <Lumen layer>
  - Integer: Light ID
  - Integer: Lumen layer
- **Set object Lumen layer**: Set Lumen layer of <Object> to <Lumen layer>
  - Object: Object (one without a shadow yet: kept for when it gets one)
  - Integer: Lumen layer

### Ambient light
- **Set ambient brightness**: Set ambient brightness to <Ambient brightness in percent>
  - Float: Ambient brightness in percent (0 = pitch black, 100 = full light in the ambient color)
- **Set ambient color**: Set ambient color to R=<Red>, G=<Green>, B=<Blue>
  - Integer: Red (0 to 255) of the ambient light (255, 255, 255 = white, black = no light)
  - Integer: Green (0 to 255) of the ambient light
  - Integer: Blue (0 to 255) of the ambient light

### Performance
- **Set lightmap pixel size**: Set lightmap pixel size to <Lightmap pixel size>
  - Integer: Lightmap pixel size (1 = sharpest, 2 = balanced, up to 16 = fastest)
- **Set shadow rays per light**: Set shadow rays per light to <Most shadow rays per light>
  - Integer: Most shadow rays per light (32 to 4095; 1024 = default; more = smoother shadows)
- **Set shadow precision**: Set shadow precision to <Shadow precision in pixels>
  - Integer: Shadow precision in pixels (1 = pixel by pixel, 2 = balanced, up to 16)
- **Set colored lights**: Set colored lights: <Colored lights>
  - Integer: Colored lights (1 = on, 0 = off: every light is white)
- **Set light calculation frame skipping**: Set light calculation frame skipping to <Most frames the lighting may skip when it is slow>
  - Integer: Most frames the lighting may skip when it is slow (0 = never, 3 = default)
- **Set light image memory limit**: Set light image memory limit to <Memory limit for masks and projections, in MB> MB
  - Float: Memory limit for masks and projections, in MB

### Lumen debug
- **Create crash report**: Create crash report at <Report file path, e.g. Appdir$ + "lumen-crash.txt">
  - Text: Report file path, e.g. Appdir$ + "lumen-crash.txt" (written only if Lumen crashes)
- **Create log file**: Create log file at <Log file path, e.g. Appdir$ + "lumen-log.txt">
  - Text: Log file path, e.g. Appdir$ + "lumen-log.txt" (at most once a second)

## Conditions

- **On light created** (trigger): %o : On light created
- **Light exists**: %o : Light <Light ID> exists
- **Light is inside an obstacle**: %o : Light <Light ID> is inside an obstacle
- **Object is lit (all lights)**: %o : <Object> is lit at least <Light amount in percent> (where: <Where to check>)
- **Object is lit (single light)**: %o : <Object> is lit at least <Light amount in percent, from this light alone> by light <Light ID> (where: <Where to check>)
- **Position is lit (all lights)**: %o : (<X position>, <Y position>) is lit at least <Light amount in percent>
- **Position is lit (single light)**: %o : (<X position>, <Y position>) is lit at least <Light amount in percent, from this light alone> by light <Light ID>

## Expressions

- **ID of the last created light**: `LastCreatedLightID()` returns Integer
- **Number of lights**: `NumberOfLights()` returns Integer
- **Number of lights on screen**: `NumberOfLightsOnScreen()` returns Integer
- **Global illumination**: `GlobalIllumination()` returns Float
- **Global illumination reach**: `GlobalIlluminationReach()` returns Float
- **Global illumination depth into walls**: `GlobalIlluminationDepth()` returns Float
- **Bloom**: `Bloom()` returns Float
- **Bloom brightness**: `BloomBrightness()` returns Float
- **Bloom size**: `BloomSize()` returns Float
- **Dithering steps**: `DitheringSteps()` returns Integer
- **Dithering pattern size**: `DitheringPatternSize()` returns Integer
- **Shape**: `LightShape$(Light ID)` returns Text
- **X position**: `LightX(Light ID)` returns Float
- **Y position**: `LightY(Light ID)` returns Float
- **Reach (radius)**: `LightReach(Light ID)` returns Float
- **X radius**: `LightRadiusX(Light ID)` returns Float
- **Y radius**: `LightRadiusY(Light ID)` returns Float
- **Cone width**: `LightConeWidth(Light ID)` returns Float
- **Angle**: `LightAngle(Light ID)` returns Float
- **Enabled**: `LightEnabled(Light ID)` returns Integer
- **Brightness**: `LightBrightness(Light ID)` returns Float
- **Color**: `LightColor(Light ID)` returns Integer
- **Center fade**: `LightCenterFade(Light ID)` returns Float
- **Edge fade**: `LightEdgeFade(Light ID)` returns Float
- **Mask frame**: `LightMaskFrame(Light ID, Mask slot)` returns Integer
- **Mask X offset (pixels)**: `LightMaskX(Light ID, Mask slot)` returns Float
- **Mask Y offset (pixels)**: `LightMaskY(Light ID, Mask slot)` returns Float
- **Mask angle (degrees)**: `LightMaskAngle(Light ID, Mask slot)` returns Float
- **Mask scale X**: `LightMaskScaleX(Light ID, Mask slot)` returns Float
- **Mask scale Y**: `LightMaskScaleY(Light ID, Mask slot)` returns Float
- **Mask speed X (pixels per second)**: `LightMaskSpeedX(Light ID, Mask slot)` returns Float
- **Mask speed Y (pixels per second)**: `LightMaskSpeedY(Light ID, Mask slot)` returns Float
- **Mask turning speed (degrees per second)**: `LightMaskTurnSpeed(Light ID, Mask slot)` returns Float
- **Projection frame**: `LightProjectionFrame(Light ID, Projection slot)` returns Integer
- **Projection X offset (pixels)**: `LightProjectionX(Light ID, Projection slot)` returns Float
- **Projection Y offset (pixels)**: `LightProjectionY(Light ID, Projection slot)` returns Float
- **Projection angle (degrees)**: `LightProjectionAngle(Light ID, Projection slot)` returns Float
- **Projection scale X**: `LightProjectionScaleX(Light ID, Projection slot)` returns Float
- **Projection scale Y**: `LightProjectionScaleY(Light ID, Projection slot)` returns Float
- **Projection speed X (pixels per second)**: `LightProjectionSpeedX(Light ID, Projection slot)` returns Float
- **Projection speed Y (pixels per second)**: `LightProjectionSpeedY(Light ID, Projection slot)` returns Float
- **Projection turning speed (degrees per second)**: `LightProjectionTurnSpeed(Light ID, Projection slot)` returns Float
- **Soft shadow**: `LightSoftShadow(Light ID)` returns Float
- **Haze**: `LightHaze(Light ID)` returns Float
- **Haze streaks**: `LightHazeStreaks(Light ID)` returns Float
- **Dust density**: `LightDustDensity(Light ID)` returns Float
- **Area light**: `LightArea(Light ID)` returns Float
- **Light spill**: `LightSpill(Light ID)` returns Float
- **Lens flare**: `LightLensFlare(Light ID)` returns Float
- **Emissive glow**: `LightGlow(Light ID)` returns Float
- **Shadows**: `LightShadows(Light ID)` returns Integer
- **Depth into walls**: `LightDepthIntoWalls(Light ID)` returns Float
- **Depth into walls fade**: `LightDepthFade(Light ID)` returns Float
- **Light height**: `LightHeight(Light ID)` returns Float
- **Object height**: `ObjectHeight(Fixed value of the object)` returns Float
- **Backdrop height**: `BackdropHeight()` returns Float
- **Lumen layer**: `LightLumenLayer(Light ID)` returns Integer
- **Object Lumen layer**: `ObjectLumenLayer(Fixed value of the object)` returns Integer
- **Light amount at object (all lights)**: `LightAmountAtObject(Fixed value of the object, Where to check)` returns Float
- **Light amount at object (single light)**: `LightAmountAtObjectByLight(Light ID, Fixed value of the object, Where to check)` returns Float
- **Light amount at position (all lights)**: `LightAmountAtPosition(X position, Y position)` returns Float
- **Light amount at position (single light)**: `LightAmountAtPositionByLight(Light ID, X position, Y position)` returns Float
- **Ambient brightness**: `AmbientBrightness()` returns Float
- **Ambient color**: `AmbientColor()` returns Integer
- **Total memory use (MB)**: `TotalMemoryUse()` returns Float
- **Light mask and projection memory use (MB)**: `LightImageMemoryUse()` returns Float
- **Lumen processing time per frame (ms)**: `ProcessingTimePerFrame()` returns Float
- **Last error message**: `LastErrorMessage$()` returns Text
- **Debug information**: `DebugInformation$()` returns Text

## Editor properties

- **Ambient light** (heading): Light everywhere in the frame, before any light is added
  - **Ambient brightness (percent)** (slider 0 to 100): Brightness without any light (0 = pitch black, 100 = full light in the ambient color) (default: 10)
  - **Ambient color** (color): Tints the ambient light. White = no tint, black = no ambient light (default: 16777215)
- **Shadows** (heading): What casts shadows
  - **Backdrops cast shadows** (checkbox): Backdrop obstacles and platforms cast shadows (default: True)
  - **Use exact object shapes for shadows** (checkbox): Shadows follow each object's image. Off: its rectangle (slightly faster) (default: True)
- **Performance** (heading): Speed against sharpness
  - **Lightmap pixel size** (number 1 to 16): Screen pixels per lighting pixel. Lower is sharper, higher is faster (default: 2)
  - **Shadow rays per light** (number 32 to 4095): Most shadow rays per light, 32 to 4095. Fewer is faster, with rougher shadows (default: 1024)
  - **Shadow precision (px)** (number 1 to 16): How finely walls are traced, in pixels. Lower is more exact, higher is faster. Raised on very large frames (default: 2)
  - **Colored lights** (checkbox): Lights tint what they light. Off: every light is white (default: True)
  - **Light calculation frame skipping** (number 0 to 10): Most frames the lighting may skip when it is slow (0 = never) (default: 3)
  - **Light image memory limit (MB)** (number 1 to 1024): Memory for masks and projections. Above it, the frames used least recently are let go (default: 32)
- **Debug** (heading): Help with finding mistakes while you test
  - **Send errors to output window** (checkbox): Errors show in the Output window of the Fusion 2.5+ debugger while you test. Never in a built game (default: True)
