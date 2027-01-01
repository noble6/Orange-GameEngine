# Assets, import and streaming

Put files into the project folder and use them. There is no import step to start and nothing to set up: pictures (PNG, JPEG, TGA, BMP), models (glTF, GLB, OBJ), sounds (WAV) and materials show up in Assets, and changes on disk are picked up while the editor runs.

## What happens on import

* **Pictures** are read on all processor cores in the background, get their mips, and are compressed: BC7 for colors and data, BC5 for normal maps. Up to 64 texels across they stay as they are. Meanwhile a small version is shown. The status bar counts what is still to do.
* **Models** get their vertices sorted for the GPU and up to five detail levels per mesh.

Results are kept in `~/.cache/orange`, under a fingerprint of the file they came from, so every project that uses the same picture shares one result. Set `ORANGE_CACHE` to keep them elsewhere. The editor keeps it below 8 GB by removing what was not used for the longest time, and it can be deleted at any time. Exported games bring their results along.

You can still make `.ogt` files yourself with `orange_texcomp`, for example with `--best` for the highest quality, or `--mask` for a single channel in half the memory.

## Models from Blender

Save your `.blend` file in the project folder, or drop it on the window, and drag it from Assets into the scene. Orange starts Blender without its window to convert it, which takes a few seconds, and from then on saving in Blender updates the open scene. **Edit in Blender** in its menu in Assets opens it there. What Orange made of it is the `.blend.glb` file next to it. Scenes refer to that one, so whoever only plays the game or has no Blender needs nothing else, and exported games leave the `.blend` file out. Scripts inside of a `.blend` file are not run. If Blender is not found, name its program in the variable `ORANGE_BLENDER`.

Or export glTF by hand, where `.glb` keeps everything in one file. Draco and meshoptimizer compression can be read. What arrives:

* The modifiers that are switched on, if you use the `.blend` file itself. When exporting by hand, tick **Apply Modifiers**.
* Objects with their hierarchy, names, and materials: base color, roughness, metal, normal map, occlusion, and glow as a color or a picture.
* Cut-outs such as leaves and fences, and two-sided surfaces. Holes are holes for shadows and bounced light too. Objects that use neither cost the same as before.
* Skeletons and their clips. Distant detail levels keep the vertices that bends need.
* Shape keys, also called blend shapes or morph targets. The object gets a **ShapeKeys** component with a slider for each, and clips that animate them play. Up to eleven can be in use on one object at a time.
* Lights, with the strength they have in Blender, and cameras. Switch on **primary** for the camera that the game should use.

A placed model stays linked to its file. Save or export again, and the open scene follows within half a second: new objects appear, removed ones go, and everything that you changed in the scene stays, such as another material or an added script. Objects are recognized by their names, so renaming one in Blender makes it a new one. **Unlink** in the Inspector makes them normal objects. While a game runs in the editor, the new version waits until you stop.

Parts of a model are named `models/house.glb#Wall.0` for the first material of the mesh Wall, and `models/house.glb#mat:Brick` for a material. Meshes without a name, or with one that is used twice, are numbered: `#mesh3.0`, `#material2`. The numbers work for every part.

## Texture streaming

Only the detail that can be seen is in GPU memory. While the GPU sorts out what is visible, it also writes down how large one repeat of each material's texture is on screen where it is nearest. The engine reads the mips that follow from this from disk and puts them into the picture as they arrive. The smallest mips are always there, so nothing is ever missing.

What is not in view any more stays as long as there is room. **Texture memory** in Render Settings limits it, by default to a third of the memory of the GPU. When a view needs more than that, the nearest textures stay sharp and the others lose a mip.

The Profiler shows how much is loaded, and how much it would be without streaming.

Measured with 72 pictures of 2048 x 2048 and six models of 490,000 triangles, on a Core i9-10900K and a Radeon RX 6600:

| | Before import and streaming existed | Now |
| --- | --- | --- |
| First start, everything imported | 9.0 s | 16.3 s, or at once with pictures that arrive while you work |
| Every later start | 9.0 s | 0.9 s |
| Textures in GPU memory | 1,540 MB | 40 MB |
| Difference to full textures | | 63 dB, no pixel off by more than 7 of 255 |

For benchmarks, `orange_player` has `--no-streaming`, `--texture-memory=MB`, and `--live-loading`, which does not wait for textures when it renders offscreen.
