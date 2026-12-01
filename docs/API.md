# Lumen API reference

Generated from `extension/gen_ext_json.py`. IDs are list positions and never change once released.
Object parameters make Fusion run the action once for every selected instance of the chosen object.

## Actions

In the order of the action menu.

### Lights

#### Lights > Create or delete lights
- **Create light at position**: Create light <Light ID> at X=<X position>, Y=<Y position>, radius <Radius in pixels>, brightness <Brightness>, Lumen layer <Lumen layer>
  - Integer: Light ID (-1 = pick a free one; LastCreatedLightID( gives it)
  - Float: X position
  - Float: Y position
  - Float: Radius in pixels
  - Float: Brightness (0 to 100)
  - Integer: Lumen layer (lights and objects on the same Lumen layer interact: the objects cast shadows from those lights)
- **Create and attach light at object**: Create light <Light ID> on <Object to attach the light to>, radius <Radius in pixels>, brightness <Brightness>, Lumen layer <Lumen layer>, offset X=<Offset X from the object's hot spot>, Y=<Offset Y from the object's hot spot>
  - Integer: Light ID (-1 = pick a free one; LastCreatedLightID( gives it)
  - Object: Object to attach the light to
  - Float: Radius in pixels
  - Float: Brightness (0 to 100)
  - Integer: Lumen layer (lights and objects on the same Lumen layer interact: the objects cast shadows from those lights)
  - Float: Offset X from the object's hot spot
  - Float: Offset Y from the object's hot spot
- **Delete light**: Delete light <Light ID>
  - Integer: Light ID
- **Delete all lights**: Delete all lights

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
- **Set light rotation**: Set rotation of light <Light ID> to <Rotation in degrees>
  - Integer: Light ID
  - Float: Rotation in degrees (0 = right, 90 = up, counter-clockwise as Fusion's angles); turns ellipses, rectangles and cones
- *Brightness and color*
- **Set light brightness**: Set brightness of light <Light ID> to <Brightness>
  - Integer: Light ID
  - Float: Brightness (0 = off, 100 = full)
- **Set light color**: Set color of light <Light ID> to R=<Red>, G=<Green>, B=<Blue>
  - Integer: Light ID
  - Integer: Red (0 to 255; 255, 255, 255 = white, no tint)
  - Integer: Green (0 to 255)
  - Integer: Blue (0 to 255)

##### Lights > Update light > Set light fade
- **Set center fade**: Set center fade of light <Light ID> to <Center fade: how the light fades from its center to its edge>
  - Integer: Light ID
  - Float: Center fade: how the light fades from its center to its edge (1 = evenly, 2 = smooth glow, higher = a bright core that drops off quickly)
- **Set edge fade**: Set edge fade of light <Light ID> to <Edge fade in pixels: the light's outline fades out over this distance>
  - Integer: Light ID
  - Float: Edge fade in pixels: the light's outline fades out over this distance (cone sides, rectangle corners; 0 = a hard outline)
- *Effects*

##### Lights > Update light > Light mask
- **Set light mask**: Set mask of light <Light ID> to animation <Animation number>, direction <Direction> of <Active object whose animation is the mask>, <Frames per second> fps, loop <Loop>, start frame <Start frame>
  - Integer: Light ID
  - Object: Active object whose animation is the mask (dark parts block the light)
  - Integer: Animation number (0 = Stopped, 1 = Walking, ...)
  - Integer: Direction (0 to 31)
  - Float: Frames per second (0 = stand still on the start frame)
  - Integer: Loop (1 = yes, 0 = no)
  - Integer: Start frame (-1 = random, so lights do not move in step)
- **Remove light mask**: Remove mask of light <Light ID>
  - Integer: Light ID

##### Lights > Update light > Light projection
- **Set light projection**: Set projection of light <Light ID> to animation <Animation number>, direction <Direction> of <Active object whose animation the light projects>, <Frames per second> fps, loop <Loop>, start frame <Start frame>
  - Integer: Light ID
  - Object: Active object whose animation the light projects (its colours tint the light)
  - Integer: Animation number (0 = Stopped, 1 = Walking, ...)
  - Integer: Direction (0 to 31)
  - Float: Frames per second (0 = stand still on the start frame)
  - Integer: Loop (1 = yes, 0 = no)
  - Integer: Start frame (-1 = random, so lights do not move in step)
- **Remove light projection**: Remove projection of light <Light ID>
  - Integer: Light ID

##### Lights > Update light > Light effect
- *Effects on individual lights*
- **Soft shadow (DX11)**: Set soft shadow of light <Light ID> to <Soft shadow: the light's size in pixels>
  - Integer: Light ID
  - Float: Soft shadow: the light's size in pixels (0 = hard, up to 255); softer further from the wall. Direct3D 11 only
- **Haze (DX11)**: Set haze of light <Light ID> to <Haze>
  - Integer: Light ID
  - Float: Haze (0 to 100): a veil of the light's colour over what it lights, like light in dusty or foggy air; shadows stay clear. Direct3D 11 only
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
- *Light state*
- **Set light Lumen layer**: Set Lumen layer of light <Light ID> to <Lumen layer>
  - Integer: Light ID
  - Integer: Lumen layer (lights and objects on the same Lumen layer interact: the objects cast shadows from those lights)
- **Enable / disable light**: Set light <Light ID> on: <On>
  - Integer: Light ID
  - Integer: On (1) or off (0)

#### Lights > Global light effects
- **Set global illumination (DX11)**: Set global illumination to <Strength in percent: brightness of the bounced light compared with the light hitting the walls> percent, reach <Reach in pixels: how far the bounced light travels> px, depth into walls <Depth into walls in pixels: how deep the bounced light goes into walls>
  - Float: Strength in percent: brightness of the bounced light compared with the light hitting the walls (0 = off, 100 = as bright)
  - Float: Reach in pixels: how far the bounced light travels (16 to 2048, 160 = default)
  - Float: Depth into walls in pixels: how deep the bounced light goes into walls (-1 = as deep as the lights)

#### Lights > Light settings
- **Attach light to object**: Attach light <Light ID> to <Object to follow>, offset X=<Offset X from the object's hot spot>, Y=<Offset Y from the object's hot spot>
  - Integer: Light ID
  - Object: Object to follow
  - Float: Offset X from the object's hot spot
  - Float: Offset Y from the object's hot spot
- **Detach light from object**: Detach light <Light ID> from its object
  - Integer: Light ID

### Shadows

#### Shadows > Add shadow casting objects
- **Add shadow at active object**: Add shadow at <Object that casts shadows>, Lumen layer <Lumen layer>
  - Object: Object that casts shadows (an Active, or another extension's object such as a tile map: its collision mask is used)
  - Integer: Lumen layer (lights and objects on the same Lumen layer interact: the objects cast shadows from those lights)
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

#### Shadows > Update shadow
- **Set active object Lumen layer**: Set Lumen layer of <Object> to <Lumen layer>
  - Object: Object (it casts shadows from now on)
  - Integer: Lumen layer (lights and objects on the same Lumen layer interact: the objects cast shadows from those lights)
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
- **Create crash report**: Create crash report at <Report file path>
  - Text: Report file path (e.g. Appdir$ + "lumen-crash.txt"). Written only at a crash, with a .dmp of the same name
- **Create log file**: Create log file at <File path of the log>
  - Text: File path of the log (e.g. Appdir$ + "lumen-log.txt"). Written once, now: Lumen's state, recent steps and warnings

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
- **Debug: scene colour check (DX11)**: Debug: scene colour check <On>
  - Integer: On (1) or off (0): once a second DebugInfo shows what Fusion's screen holds when Lumen draws (size, colours at 5 points)
- **Debug: crash now**: Debug: crash now (tests Create crash report)

## Conditions

- **On light created** (trigger): %o : On light created
- **Light exists**: %o : Light <Light ID> exists
- **Light is inside an obstacle**: %o : Light <Light ID> is inside an obstacle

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
- **Mask frame**: `LightMaskFrame(Light ID)` returns Integer
- **Projection frame**: `LightProjectionFrame(Light ID)` returns Integer
- **Center fade**: `LightCenterFade(Light ID)` returns Float
- **Enabled**: `LightEnabled(Light ID)` returns Integer
- **Depth into walls**: `LightDepthIntoWalls(Light ID)` returns Float
- **Lumen layer**: `LightLumenLayer(Light ID)` returns Integer
- **Memory usage**: `MemoryUsage$()` returns Text
- **Soft shadow**: `LightSoftShadow(Light ID)` returns Float
- **Haze**: `LightHaze(Light ID)` returns Float
- **Global illumination**: `GlobalIllumination()` returns Float
- **Global illumination reach**: `GlobalIlluminationReach()` returns Float
- **Global illumination depth into walls**: `GlobalIlluminationDepth()` returns Float
- **Area light**: `LightArea(Light ID)` returns Float
- **Light spill**: `LightSpill(Light ID)` returns Float

## Editor properties

- **Ambient light** (heading): Light everywhere in the frame, before any light is added
  - **Ambient brightness (%)** (slider 0 to 100): How bright the frame is with no lights. 0 = pitch black, 100 = no darkness at all (default: 10)
  - **Ambient color** (colour): Colour of the darkness. Black for plain night, dark blue for moonlight, dark red for a cave or an alarm (default: 0)
- **Shadows** (heading): What casts shadows
  - **Backdrops cast shadows** (checkbox): Backdrops whose obstacle type is Obstacle or Platform block light (default: True)
  - **Use exact object shapes for shadows** (checkbox): Shadows follow each object's image, so its transparent parts let light through. Off: each object's rectangle casts the shadow (slightly faster) (default: True)
- **Performance** (heading): Speed against sharpness
  - **Lightmap pixel size** (number 1 to 16): Resolution of the lighting: one lightmap pixel covers this many screen pixels each way. 1 is the sharpest and slowest; 2 is balanced; 4 or more is faster and softer (4 has a quarter of the pixels of 2). This setting has the biggest effect on speed (default: 2)
  - **Shadow rays per light** (number 32 to 4096): Most shadow rays a light casts. Small lights cast fewer (about one per lightmap pixel around their edge), so this only matters for big lights: more rays = smoother shadow edges far from the light; fewer = faster when many lights move. 1024 suits most games (default: 1024)
  - **Shadow precision (px)** (number 1 to 16): How finely Lumen traces walls for shadows, in pixels; smaller is finer. 1 follows walls pixel by pixel, 2 is balanced. Large maps need more memory at fine settings: if it would go over about 64 MB, Lumen uses the next larger size and says so in DebugInfo (default: 2)
  - **Colored lights** (checkbox): Lights tint what they light in their colour. Off: every light is white, which makes updating the lighting several times cheaper when many coloured lights move (default: True)
  - **Light calculation frame skipping** (number 0 to 10): Keeps the frame rate up when the lighting is expensive to update, for example a big light moving every frame. Lumen times each lighting update; when one takes long, the lighting skips up to this many frames before the next update, so the game keeps its speed and a moving light trails a little behind its object instead. Cheap updates never skip, and still scenes are not affected. 0 = never skip: the lighting is always exact, but the frame rate may drop. Higher = smoother, with more trailing. 3 suits most games (default: 3)
