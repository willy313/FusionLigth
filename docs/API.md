# Lumen API reference

Generated from `extension/gen_ext_json.py`. IDs are list positions and never change once released.
Object parameters make Fusion run the action once for every selected instance of the chosen object.

## Actions

### Ambient light
- **Set ambient light level**: Set ambient light level to <Ambient level> (0 = pitch black, 1 = fully lit)
  - Float: Ambient level (0 to 1)

### Lights
- **Create or update light**: Create light <Light ID> at X=<X position>, Y=<Y position> (radius <Radius in pixels>, brightness <Brightness>, shadow layer <Shadow layer>)
  - Integer: Light ID (-1 = pick one automatically)
  - Float: X position
  - Float: Y position
  - Float: Radius in pixels
  - Float: Brightness (0 to 1)
  - Integer: Shadow layer (Fusion layer number)
- **Delete light**: Delete light <Light ID>
  - Integer: Light ID
- **Delete all lights**: Delete all lights
- **Move light**: Move light <Light ID> to X=<X position>, Y=<Y position>
  - Integer: Light ID
  - Float: X position
  - Float: Y position
- **Set light radius**: Set radius of light <Light ID> to <Radius in pixels> pixels
  - Integer: Light ID
  - Float: Radius in pixels
- **Set light brightness**: Set brightness of light <Light ID> to <Brightness>
  - Integer: Light ID
  - Float: Brightness (0 to 1)
- **Set light falloff**: Set falloff of light <Light ID> to <Falloff> (1 = linear, 2 = smooth, higher = tighter)
  - Integer: Light ID
  - Float: Falloff
- **Turn light on or off**: Turn light <Light ID> on or off: <On> (1 = on, 0 = off)
  - Integer: Light ID
  - Integer: On (1) or off (0)

### Objects
- **Create light on object**: Create light <Light ID> on <Object to attach the light to> (radius <Radius in pixels>, brightness <Brightness>, shadow layer <Shadow layer>, offset X=<Offset X>, Y=<Offset Y>)
  - Integer: Light ID (-1 = pick one automatically)
  - Object: Object to attach the light to
  - Float: Radius in pixels
  - Float: Brightness (0 to 1)
  - Integer: Shadow layer (Fusion layer number)
  - Float: Offset X
  - Float: Offset Y
- **Attach existing light to object**: Attach light <Light ID> to <Object to follow> (offset X=<Offset X>, Y=<Offset Y>)
  - Integer: Light ID
  - Object: Object to follow
  - Float: Offset X
  - Float: Offset Y
- **Detach light from object**: Detach light <Light ID> from its object
  - Integer: Light ID

### Shadows
- **Add obstacle rectangle**: Add obstacle on shadow layer <Shadow layer> at X=<X position>, Y=<Y position>, size <Width> x <Height>
  - Integer: Shadow layer (Fusion layer number)
  - Integer: X position
  - Integer: Y position
  - Integer: Width
  - Integer: Height
- **Clear obstacles on a layer**: Clear all obstacle rectangles on shadow layer <Shadow layer>
  - Integer: Shadow layer (Fusion layer number)
- **Make object cast shadows**: Make <Object that casts shadows> cast shadows on shadow layer <Shadow layer>
  - Object: Object that casts shadows
  - Integer: Shadow layer (Fusion layer number)
- **Stop object casting shadows**: Stop <Object> casting shadows
  - Object: Object
- **Set shadow shape mode**: Set shadow shape mode to <Mode> (1 = follow the object's transparency, 0 = bounding box)
  - Integer: Mode (1 = shape, 0 = box)
- **Set backdrop shadows**: Backdrop shadows <On> (1 = on, 0 = off) from Fusion layer <Fusion layer the backdrops are on> (0 = all) onto shadow layer <Shadow layer whose lights they block> (0 = all), platforms too <Platform backdrops cast shadows too> (1/0)
  - Integer: On (1) or off (0)
  - Integer: Fusion layer the backdrops are on (0 = all layers)
  - Integer: Shadow layer whose lights they block (0 = all shadow layers)
  - Integer: Platform backdrops cast shadows too (1/0)
- **Read backdrops again**: Read backdrop obstacles again (after adding or removing backdrops)

### Settings
- **Set lightmap pixel size**: Set lightmap pixel size to <Pixel size> (1 = sharpest, 4 = fastest)
  - Integer: Pixel size (1 to 16)
- **Debug: render options**: Debug: method <Method> (-1 auto, 0-3), shade levels <Shade levels>, invert blend <Invert blend direction>, transparent <Transparent flag of the blit>, copy-alpha <Copy-alpha blit flag>, smooth <Anti-alias> (-1 = default, 0 = off, 1 = on)
  - Integer: Method (-1 = automatic, 0 = alpha lock, 1 = alpha surface, 2 = rectangles, 3 = PNG texture)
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
- **Set texture tile size**: Set texture tile size to <Tile size> lightmap pixels (0 = one texture for the whole lightmap)
  - Integer: Tile size (0 = one texture, 16 to 1024)
- **Debug: texture format**: Debug: texture format <Format> (0 = RGBA, 1 = grey + alpha, 2 = palette)
  - Integer: Format (0 = RGBA, 1 = grey + alpha, 2 = palette)
- **Set maximum lightmap updates per second**: Set maximum lightmap updates to <Updates per second> per second (0 = no limit)
  - Integer: Updates per second (0 = no limit)
- **Debug: shadow shape source**: Debug: read shadow shapes from <Source> (0 = copy + collision mask, 1 = copy + alpha plane, 2 = image bank's own mask)
  - Integer: Source (0 = copy + collision mask, 1 = copy + alpha plane, 2 = image bank's own mask)
- **Debug: backdrop test meaning**: Debug: Fusion's backdrop test answers TRUE for <Meaning> (0 = detect, 1 = obstacle, 2 = free space)
  - Integer: Meaning (0 = detect, 1 = obstacle, 2 = free space)

## Conditions

- **On light created** (trigger): %o : On light created
- **Light exists**: %o : Light <Light ID> exists

## Expressions

- **Number of lights**: `NumberOfLights()` returns Integer
- **ID of the last created light**: `LastCreatedLightID()` returns Integer
- **Light X position**: `LightX(Light ID)` returns Float
- **Light Y position**: `LightY(Light ID)` returns Float
- **Light radius**: `LightRadius(Light ID)` returns Float
- **Light brightness**: `LightBrightness(Light ID)` returns Float
- **Ambient light level**: `AmbientLevel()` returns Float
- **Debug information**: `DebugInfo$()` returns Text
- **Last error message**: `LastError$()` returns Text

## Editor properties

- **Backdrop obstacles**: Backdrops whose obstacle type is Obstacle or Platform cast shadows (read from Fusion's collision mask). See also Set backdrop shadows (default: True)
- **Pixel size**: Lightmap pixel size in screen pixels (1-8). 1 is sharpest and slowest, 4 is a good fast setting (default: 2)
