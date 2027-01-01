# Light, camera, water and decals

Everything here can be switched off in Window, Render Settings. What a scene does not use costs nothing: the passes are not even recorded.

## Bounced light

What the sun, the sky, lamps and glowing surfaces light up passes that light on, in its own color and as often as it takes. A lamp in a red room makes the room red. Nothing is baked: open a door or switch a lamp off, and the light follows within about a second.

The scene around the camera is kept in 64 x 64 x 64 cells, and 32 x 32 x 32 probes trace rays through them. **Bounce distance** in the Environment panel sets how far that reaches, and so how fine it is.

Things smaller than a cell are taken from the picture itself: for every second pixel each way, the surfaces around it that are on the screen keep light away by just the part of the view that they fill, and give what they send out themselves instead. So a red box colors the floor in front of it, and its shadow is not black. That is **Fine bounces** in Render Settings. It needs ambient occlusion and **Temporal**, and it cannot know of what is not on the screen.

The 256 nearest lamps count. Lamps were often added to imitate bounced light: switch **Bounces** off for those, or remove them.

While light changes, this takes about 0.35 ms at 1080p, with 1 flickering lamp or with 256. Once everything is still, it stops. Fine bounces take up to 0.3 ms more than ambient occlusion alone, all the time. Measured on a Radeon RX 6600.

## Light in fog

With fog in the Environment panel, the sun and all lamps light the air. Shadows cut shafts into it, and a lamp glows in mist. **Fog light** sets how strong that is.

A volume of 160 x 90 x 64 cells in front of the camera collects the light, reusing the shadow maps and the lists of lamps that surfaces use, and blends over a few frames. Beyond the shadow distance the fog follows a formula. 0.2 ms at 1080p.

## Camera

| Camera | |
| --- | --- |
| Focus | Distance that is sharp, in meters. 0 keeps everything sharp |
| Focus blur | Blur far out of focus, in percent of the picture height |
| Motion blur | Part of a frame that the shutter stays open. 0.5 looks like film |

Both kinds of blur share one set of samples at half resolution: 0.6 ms at 1080p. Scripts can change them: `self.entity:get("Camera").focus = distance`. The view in the editor stays sharp, play the game to see them.

**Eye adaptation** in the Environment panel lets the exposure follow the light, from 0 (off) to 1 (a night looks as bright as a day). It reads the last step of the bloom, so it needs that.

## Decals

Create, Decal lays a material over whatever is inside its box: dirt, signs, bullet holes. The picture faces up along Y, the alpha of the color texture is its shape, and roughness, metal and normal maps work too. `builtin:splat`, `builtin:hole` and `builtin:scorch` are ready to use as color textures.

```lua
local hit = Physics.raycast(from, direction)
if hit then
  Scene.decal("materials/hole.mat", hit.point, hit.normal, {size = 0.3, life = 20, on = hit.entity})
end
```

`on` makes it move along with something. `life` removes it after some seconds, `fade` is how long it takes to vanish.

Decals change a surface before it is lit, so light and shadow treat them as part of it. They are sorted into the same grid as the lamps, and a pixel only looks at the ones near it, 15 at most. 1000 in view cost 0.27 ms at 1080p. Objects opt out with Decals in their mesh component.

## Water

Create, Water adds a lake or a sea. Drag it to its height and set width and length.

| Water | |
| --- | --- |
| Color, clarity | What white things look like through that many meters of water |
| Wave height, length, direction, speed | The largest waves. Seven smaller ones follow from them |
| Choppiness | Sharp crests |
| Ripples, foam, caustics | Small structure, white water at shores and crests, sunlight on the ground |

Water reflects what is on screen, bends the view of what lies below, and swallows light with depth. The surface is a grid of rings around the camera, so the detail goes where it can be seen. Below the surface the fog takes over the color of the water, with shafts of light. A lake that fills the lower half of the view costs 0.9 ms at 1080p.

Physics and scripts use the same waves that are drawn. Rigid bodies float by their **Buoyancy**: 2 floats half out of the water, below 1 sinks. Characters float with the head up, `entity.submerged` tells how deep they are. `Water.height(x, z)` returns the height of the waves.

Grass and scattered things do not grow under water, and agents only wade through as much as **Max water** of the navigation area.
