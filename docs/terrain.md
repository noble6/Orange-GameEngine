# Terrain

Open the Terrain panel (Create, Terrain), pick a size, and press Create landscape. A seed, the height, the size of the hills, how sharp the ridges are and how long it rained decide how it looks. Create flat ground starts from nothing.

## Brushes

Drag with the left mouse button in the viewport while the panel is open.

| Brush | Effect |
| --- | --- |
| Raise, Lower | Shift swaps them, Ctrl smooths |
| Smooth | Takes the edges off |
| Flatten | Pulls the ground to the height where the stroke began |
| Noise | Adds bumps |
| Erode | Lets it rain: soil washes downhill and gathers in the valleys |
| Paint | Covers the ground with one of four layers |

`[` and `]` change the size of the brush. Every stroke can be undone. The ground is saved together with the scene, in its own `.terrain` file.

Paint by height and slope covers steep ground with layer 3 and high ground with layer 4. Each layer is an ordinary material.

## Grass

Any material can grow grass: give it a Grass Height above zero, and set the density, the width of a blade and the color of the tips. It grows wherever a terrain is painted with that material, so the Paint brush is also the brush for grass. Wind speed and direction are part of the scene settings. Characters and agents push the blades near them aside.

Nothing is stored per blade. Every frame the GPU places the blades around the camera from the heights and the painted weights, leaves out what is outside the view or hidden, and draws the rest. Far places have fewer but wider blades and end in the color of the ground, so there is no visible edge. The distance and the density for all grass are in the Diagnostics panel.

A 1080p view filled with grass costs about 0.3 ms on a Radeon RX 6600. Grass receives shadows but does not cast them.

## What it costs

The ground is split into chunks of 64 by 64 cells. Each has five detail levels and goes through the same culling on the GPU as any other mesh. Chunks share one set of indices. Only the layers present at a pixel are read.

Physics and ray casts read the heights directly, so there is no collision mesh to build or to keep in memory, and a dug hole counts at once.

## In scripts

```lua
local height, normal, layer = Terrain.ground(x, z)  -- nil outside of any terrain
```

A terrain can be moved and scaled, but not turned. Sizes go up to 2048 by 2048 cells.
