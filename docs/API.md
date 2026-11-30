# Lumen API reference

Generated from `extension/gen_ext_json.py`. IDs are list positions and never change once released.
Object parameters make Fusion run the action once for every selected instance of the chosen object.

## Actions

In the order of the action menu.

### Ambient light
- **Set ambient brightness**: Set ambient brightness to <Ambient brightness> (0 = pitch black, 100 = no darkness)
  - Float: Ambient brightness (0 to 100)
- **Set ambient color**: Set ambient (darkness) color to R=<Red>, G=<Green>, B=<Blue>
  - Integer: Red (0 to 255)
  - Integer: Green (0 to 255)
  - Integer: Blue (0 to 255)

### Lights

#### Lights > Create lights
- **Create light at position**: Create light <Light ID> at X=<X position>, Y=<Y position> (radius <Radius in pixels>, brightness <Brightness>, Lumen layer <Lumen layer>)
  - Integer: Light ID (-1 = pick one automatically)
  - Float: X position
  - Float: Y position
  - Float: Radius in pixels
  - Float: Brightness (0 to 100)
  - Integer: Lumen layer (lights and objects on the same Lumen layer cast shadows)
- **Create and attach light at object**: Create light <Light ID> on <Object to attach the light to> and attach it (radius <Radius in pixels>, brightness <Brightness>, Lumen layer <Lumen layer>, offset X=<Offset X>, Y=<Offset Y>)
  - Integer: Light ID (-1 = pick one automatically)
  - Object: Object to attach the light to
  - Float: Radius in pixels
  - Float: Brightness (0 to 100)
  - Integer: Lumen layer (lights and objects on the same Lumen layer cast shadows)
  - Float: Offset X
  - Float: Offset Y

#### Lights > Delete lights
- **Delete light**: Delete light <Light ID>
  - Integer: Light ID
- **Delete all lights**: Delete all lights

#### Lights > Update light
- *Shape and position*

##### Lights > Update light > Set light shape and size
- **Circle**: Set light <Light ID> to a circle of radius <Radius in pixels>
  - Integer: Light ID
  - Float: Radius in pixels
- **Ellipse**: Set light <Light ID> to an ellipse of X radius <X radius in pixels>, Y radius <Y radius in pixels>
  - Integer: Light ID
  - Float: X radius in pixels
  - Float: Y radius in pixels
- **Rectangle**: Set light <Light ID> to a rectangle of X radius <X radius in pixels>, Y radius <Y radius in pixels> (half its width and height)
  - Integer: Light ID
  - Float: X radius in pixels (half the width)
  - Float: Y radius in pixels (half the height)
- **Cone**: Set light <Light ID> to a cone reaching <Reach in pixels> pixels, <Width in degrees> degrees wide
  - Integer: Light ID
  - Float: Reach in pixels
  - Float: Width in degrees (1 to 360)
- **Set light position**: Set position of light <Light ID> to X=<X position>, Y=<Y position>
  - Integer: Light ID
  - Float: X position
  - Float: Y position
- **Set light rotation**: Set rotation of light <Light ID> to <Rotation in degrees> degrees (0 = right, counter-clockwise)
  - Integer: Light ID
  - Float: Rotation in degrees (0 = right, 90 = up)
- *Brightness and color*
- **Set light brightness**: Set brightness of light <Light ID> to <Brightness> (0 to 100)
  - Integer: Light ID
  - Float: Brightness (0 to 100)
- **Set light color**: Set color of light <Light ID> to R=<Red>, G=<Green>, B=<Blue> (white = no tint)
  - Integer: Light ID
  - Integer: Red (0 to 255)
  - Integer: Green (0 to 255)
  - Integer: Blue (0 to 255)
- **Set light fade from center (falloff)**: Set fade from center of light <Light ID> to <Falloff> (1 = even, 2 = smooth, higher = tighter core)
  - Integer: Light ID
  - Float: Falloff (1 = even, 2 = smooth, higher = tighter core)
- **Set light softness**: Set softness of light <Light ID> to <Softness in pixels> pixels (fades its outline: cone sides, rectangle corners; 0 = hard)
  - Integer: Light ID
  - Float: Softness in pixels (0 = hard outline)
- **Enable / disable light**: Turn light <Light ID> on or off: <On> (1 = on, 0 = off)
  - Integer: Light ID
  - Integer: On (1) or off (0)
- *Light images*

##### Lights > Update light > Set light mask
- **Play object's animation**: Light <Light ID>: mask plays animation <Animation number>, direction <Direction> of <Active object holding the frames> at <Frames per second> frames per second, loop <Loop>, from frame <Start frame> (-1 = random)
  - Integer: Light ID
  - Object: Active object holding the frames
  - Integer: Animation number (0 = Stopped, 1 = Walking, ...)
  - Integer: Direction (0 to 31)
  - Float: Frames per second
  - Integer: Loop (1 = yes, 0 = no)
  - Integer: Start frame (-1 = random, so lights do not move in step)
- **Use object's image**: Light <Light ID>: mask is the image of <Active object> (follow its animation: <Follow its animation>)
  - Integer: Light ID
  - Object: Active object
  - Integer: Follow its animation (1 = follow, 0 = take the current image once)

##### Lights > Update light > Set light projection
- **Play object's animation**: Light <Light ID>: projection plays animation <Animation number>, direction <Direction> of <Active object holding the frames> at <Frames per second> frames per second, loop <Loop>, from frame <Start frame> (-1 = random)
  - Integer: Light ID
  - Object: Active object holding the frames
  - Integer: Animation number (0 = Stopped, 1 = Walking, ...)
  - Integer: Direction (0 to 31)
  - Float: Frames per second
  - Integer: Loop (1 = yes, 0 = no)
  - Integer: Start frame (-1 = random, so lights do not move in step)
- **Use object's image**: Light <Light ID>: projection is the image of <Active object> (follow its animation: <Follow its animation>)
  - Integer: Light ID
  - Object: Active object
  - Integer: Follow its animation (1 = follow, 0 = take the current image once)
- **Remove light mask**: Remove the mask of light <Light ID>
  - Integer: Light ID
- **Remove light projection**: Remove the projection of light <Light ID>
  - Integer: Light ID
- *Walls and shadows*
- **Set light depth into walls**: Set depth into walls of light <Light ID> to <How many pixels deep a light reaches into walls> pixels
  - Integer: Light ID
  - Float: How many pixels deep a light reaches into walls (0 = none)
- **Set light Lumen layer**: Set Lumen layer of light <Light ID> to <Lumen layer>
  - Integer: Light ID
  - Integer: Lumen layer

#### Lights > Light settings
- **Set default light color**: Set default color of new lights to R=<Red>, G=<Green>, B=<Blue> (white = no tint)
  - Integer: Red (0 to 255)
  - Integer: Green (0 to 255)
  - Integer: Blue (0 to 255)
- **Set default fade from center**: Set default fade from center of new lights to <Fade from center> (1 = even, 2 = smooth, higher = tighter core)
  - Float: Fade from center (1 = even, 2 = smooth, higher = tighter core)
- **Set default depth into walls**: Set default depth into walls of new lights to <How many pixels deep a light reaches into walls> pixels
  - Float: How many pixels deep a light reaches into walls (0 = none)
- **Attach light to object**: Attach light <Light ID> to <Object to follow> (offset X=<Offset X>, Y=<Offset Y>)
  - Integer: Light ID
  - Object: Object to follow
  - Float: Offset X
  - Float: Offset Y
- **Detach light from object**: Detach light <Light ID> from its object
  - Integer: Light ID

### Shadows

#### Shadows > Set shadow casting

##### Shadows > Set shadow casting > Backdrops
- **Set shadows on backdrops on/off**: Set shadows on backdrops <On> (1 = on, 0 = off)
  - Integer: On (1) or off (0)
- **Update shadows on backdrops**: Update shadows on backdrops (after adding or removing backdrops)
- **Backdrop shadow options (layers, platforms)**: Backdrop shadows <On> (1 = on, 0 = off) from Fusion layer <Fusion layer the backdrops are on> (0 = all), blocking lights on Lumen layer <Lumen layer whose lights they block> (-1 = all), platforms too <Platform backdrops cast shadows too> (1/0)
  - Integer: On (1) or off (0)
  - Integer: Fusion layer the backdrops are on (0 = all Fusion layers that scroll with the frame; parallax layers are read only when picked by number)
  - Integer: Lumen layer whose lights they block (-1 = all Lumen layers)
  - Integer: Platform backdrops cast shadows too (1/0)

##### Shadows > Set shadow casting > Active objects
- **Add shadow at active object**: Make <Object that casts shadows> cast shadows on Lumen layer <Lumen layer>
  - Object: Object that casts shadows
  - Integer: Lumen layer (lights and objects on the same Lumen layer cast shadows)
- **Add shadow at custom rectangle**: Add shadow rectangle at X=<X position>, Y=<Y position>, size <Width> x <Height> on Lumen layer <Lumen layer>
  - Integer: X position
  - Integer: Y position
  - Integer: Width
  - Integer: Height
  - Integer: Lumen layer (lights and objects on the same Lumen layer cast shadows)

#### Shadows > Remove shadow casting
- **Remove shadow at active object**: Stop <Object> casting shadows
  - Object: Object
- **Remove shadow at custom rectangle**: Remove shadow rectangle at X=<X position>, Y=<Y position>, size <Width> x <Height>
  - Integer: X position
  - Integer: Y position
  - Integer: Width
  - Integer: Height
- **Remove shadows at all active objects**: Stop all objects casting shadows
- **Remove shadows at all custom rectangles**: Remove all shadow rectangles (every shadow layer)
- **Remove shadows at custom rectangles on a Lumen layer**: Remove all shadow rectangles on Lumen layer <Lumen layer>
  - Integer: Lumen layer

#### Shadows > Shadow settings
- **Set shadow shape**: Set shadow shape to <Shape> (1 = follow the image's transparency, 0 = bounding box)
  - Integer: Shape (1 = image transparency, 0 = bounding box)
- **Set Lumen layer of active object**: Set Lumen layer of <Object> to <Lumen layer> (it casts shadows from now on)
  - Object: Object
  - Integer: Lumen layer

### Performance
- **Set lightmap pixel size**: Set lightmap pixel size to <Pixel size> (1 = sharpest, 2 = balanced, 4 or more = faster and softer)
  - Integer: Pixel size (1 to 16)
- **Set shadow rays per light**: Set shadow rays per light to <Most rays per light> at most (32 to 4096, 1024 = default)
  - Integer: Most rays per light (32 to 4096)
- **Set shadow precision**: Set shadow precision to <Precision in pixels> pixels (smaller = finer; walls are read again)
  - Integer: Precision in pixels (1 = pixel by pixel, 2 = balanced, up to 16)
- **Set colored lights on/off**: Set colored lights <On> (1 = on, 0 = off: lights are white, which is faster)
  - Integer: On (1) or off (0)
- **Set light calculation frame skipping**: Let the lighting skip up to <Most frames to skip> frames after an expensive update (0 = never skip)
  - Integer: Most frames to skip (0 = never, 3 = default; higher = smoother frame rate, lights trail more)
- **Set maximum lightmap updates per second**: Set maximum lightmap updates to <Updates per second> per second (0 = no limit)
  - Integer: Updates per second (0 = no limit)
- **Set fall back after a crash**: Set fall back after a crash <On> (1 = on, 0 = off)
  - Integer: On (1) or off (0)
- **Set write log files**: Set write log files <On> (1 = on, 0 = off)
  - Integer: On (1) or off (0)

### Light debug
- **Debug: render options**: Debug: method <Method> (-1 auto, 0-2, 4-5), shade levels <Shade levels>, invert blend <Invert blend direction>, transparent <Transparent flag of the blit>, copy-alpha <Copy-alpha blit flag>, smooth <Anti-alias> (-1 = default, 0 = off, 1 = on)
  - Integer: Method (-1 = automatic, 0 = alpha lock, 1 = alpha surface, 2 = rectangles, 4 = direct, 5 = GPU)
  - Integer: Shade levels (4 to 64; rectangles method)
  - Integer: Invert blend direction (1/0, rectangles method)
  - Integer: Transparent flag of the blit (-1 = method default, 0, 1)
  - Integer: Copy-alpha blit flag (-1 = method default, 0, 1)
  - Integer: Anti-alias (smooth) blit flag (-1 = method default, 0, 1)
- **Debug: show blend test pattern**: Debug: show blend test pattern <On> (1 = on, 0 = off)
  - Integer: On (1) or off (0)
- **Debug: shadow mask bit layout**: Debug: shadow mask bit layout <Layout> (0 = measure, 1 = low bit first, 2 = high bit of 16-bit word, 3 = high bit of byte), invert <Invert> (1/0)
  - Integer: Layout (0 = measure, 1 = low bit first, 2 = high bit of 16-bit word, 3 = high bit of byte)
  - Integer: Invert (1/0, ignored when measuring)
- **Debug: shadow shape source**: Debug: read shadow shapes from <Source> (0 = copy + collision mask, 1 = copy + alpha plane, 2 = image bank's own mask)
  - Integer: Source (0 = copy + collision mask, 1 = copy + alpha plane, 2 = image bank's own mask)
- **Debug: backdrop test meaning**: Debug: Fusion's backdrop test answers TRUE for <Meaning> (0 = detect, 1 = obstacle, 2 = free space)
  - Integer: Meaning (0 = detect, 1 = obstacle, 2 = free space)
- **Debug: GPU premultiplied alpha**: Debug: GPU method writes premultiplied colour <Premultiplied> (1/0)
  - Integer: Premultiplied (1) or not (0)
- **Debug: GPU ray casting**: Debug: graphics card casts the shadow rays <On> (1 = yes, default; 0 = the processor casts them)
  - Integer: On (1) or off (0)
- **Debug: Standard mode drawing**: Debug: Standard display mode drawing <0 = Fusion blit with a full redraw every frame> (0 = Fusion blits with a full redraw every frame, 1 = experimental: Lumen blends into the frame)
  - Integer: 0 = Fusion blit with a full redraw every frame (default), 1 = experimental: Lumen blends into the frame (faster, shows glitches)

## Conditions

- **On light created** (trigger): %o : On light created
- **Light exists**: %o : Light <Light ID> exists

## Expressions

- **Number of lights**: `NumberOfLights()` returns Integer
- **ID of the last created light**: `LastCreatedLightID()` returns Integer
- **X position**: `LightX(Light ID)` returns Float
- **Y position**: `LightY(Light ID)` returns Float
- **Radius (reach)**: `LightRadius(Light ID)` returns Float
- **Brightness (0 to 100)**: `LightBrightness(Light ID)` returns Float
- **Ambient brightness (0 to 100)**: `AmbientLevel()` returns Float
- **Debug information**: `DebugInfo$()` returns Text
- **Last error message**: `LastError$()` returns Text
- **Ambient color (Fusion color value)**: `AmbientColor()` returns Integer
- **Color (Fusion color value)**: `LightColor(Light ID)` returns Integer
- **Render method**: `RenderMethod$()` returns Text
- **Number of lights on screen**: `NumberOfLightsOnScreen()` returns Integer
- **Shape (circle, ellipse, rectangle, cone)**: `LightShape$(Light ID)` returns Text
- **Rotation (degrees)**: `LightRotation(Light ID)` returns Float
- **X radius**: `LightRadiusX(Light ID)` returns Float
- **Y radius**: `LightRadiusY(Light ID)` returns Float
- **Cone width (degrees)**: `LightConeWidth(Light ID)` returns Float
- **Softness (pixels)**: `LightSoftness(Light ID)` returns Float
- **Mask frame (-1 = none)**: `LightMaskFrame(Light ID)` returns Integer
- **Projection frame (-1 = none)**: `LightProjectionFrame(Light ID)` returns Integer
- **Fade from center**: `LightFadeFromCenter(Light ID)` returns Float
- **Enabled (1 = on, 0 = off)**: `LightEnabled(Light ID)` returns Integer
- **Depth into walls (pixels)**: `LightDepthIntoWalls(Light ID)` returns Float
- **Lumen layer**: `LightLumenLayer(Light ID)` returns Integer
- **Memory usage**: `MemoryUsage$()` returns Text

## Editor properties

- **Ambient light** (heading): Light everywhere in the frame, before any light is added
  - **Ambient brightness (%)** (slider 0 to 100): How bright the frame is with no lights. 0 = pitch black, 100 = no darkness at all (default: 10)
  - **Ambient color** (colour): Colour of the darkness. Black for plain night, dark blue for moonlight, dark red for a cave or an alarm (default: 0)
- **Default light** (heading): What new lights start with. Each light can be changed afterwards (Lights > Update light)
  - **Light color** (colour): Colour new lights tint what they light. White = no tint (plain light) (default: 16777215)
  - **Light fade from center** (list: 1 (even), 1.5, 2 (smooth), 3 (tight), 4 (very tight)): How a light fades from its centre to its edge. 1 = evenly, like a wide flat light; 2 = smooth natural glow; higher = a bright core that drops off quickly, like a candle or a spotlight (default: 2 (smooth))
  - **Light depth into walls (px)** (slider 0 to 32): How many pixels deep a light reaches into the walls (backdrops and objects) that block it, so their side facing the light looks lit. 0 = the shadow starts right at their edge. Works in steps of the lightmap pixel size (2 px by default) (default: 2)
- **Shadows** (heading): What casts shadows
  - **Backdrops cast shadows** (checkbox): Backdrops whose obstacle type is Obstacle or Platform block light (default: True)
  - **Shadow shape** (list: Follow image transparency, Bounding box): How objects cast shadows: the exact shape of their image, or their rectangle (slightly faster) (default: Follow image transparency)
- **Performance** (heading): Speed against sharpness
  - **Lightmap pixel size** (number 1 to 16): Resolution of the lighting: one lightmap pixel covers this many screen pixels each way. 1 is the sharpest and slowest; 2 is balanced; 4 or more is faster and softer (4 has a quarter of the pixels of 2). This setting has the biggest effect on speed (default: 2)
  - **Shadow rays per light** (number 32 to 4096): Most shadow rays a light casts. Small lights cast fewer (about one per lightmap pixel around their edge), so this only matters for big lights: more rays = smoother shadow edges far from the light; fewer = faster when many lights move. 1024 suits most games (default: 1024)
  - **Shadow precision (px)** (number 1 to 16): How finely Lumen traces walls for shadows, in pixels; smaller is finer. 1 follows walls pixel by pixel, 2 is balanced. Large maps need more memory at fine settings: if it would go over about 64 MB, Lumen uses the next larger size and says so in DebugInfo (default: 2)
  - **Colored lights** (checkbox): Lights tint what they light in their colour. Off: every light is white, which makes updating the lighting several times cheaper when many coloured lights move (default: True)
  - **Light calculation frame skipping** (number 0 to 10): Keeps the frame rate up when the lighting is expensive to update, for example a big light moving every frame. Lumen times each lighting update; when one takes long, the lighting skips up to this many frames before the next update, so the game keeps its speed and a moving light trails a little behind its object instead. Cheap updates never skip, and still scenes are not affected. 0 = never skip: the lighting is always exact, but the frame rate may drop. Higher = smoother, with more trailing. 3 suits most games (default: 3)
  - **Fall back after a crash** (checkbox): If the game crashes while drawing the lights, the next start skips that render method and uses the next one (GPU, direct, rectangles). Remembered in %TEMP%\Lumen-method-<game>.txt (default: True)
  - **Write log files** (checkbox): Writes Lumen-debug-<game>.log to %TEMP%, showing where a crash happened. Useful while testing (default: True)
