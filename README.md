# Orange Engine

A game engine and editor for Linux and Windows, written in C++20 and Vulkan, that treats performance as a feature you can see and control. Build scenes in the editor, script them in Lua, and know what every effect costs before you ship it.

![The editor with a scene open](docs/images/editor.jpg)

## What makes it different

**It measures instead of guessing.** The Optimizer switches each render feature off and on in the scene you have open and shows what the GPU timers gain. Set a budget in milliseconds and it applies the least visible savings until the frame fits.

![The Optimizer panel](docs/images/optimizer.jpg)

**It finds waste and fixes it.** Scene checks catch missing files, lamps that reach further than they shine, invisible shadows, duplicate materials and uncompressed textures. Most findings have a fix button, and each fix is an undo step.

**It keeps you honest later.** The same checks and budgets run from the command line, so a build can fail when a scene breaks or gets too slow.

**The simulation is deterministic, so time runs both ways.** Game logic and physics run at a fixed 60 Hz. The same input gives the same result at any frame rate. The editor records it, and lets you go back to any moment of a play session, change the script and look again.

![A paused game with the timeline](docs/images/timeline.jpg)

## Features

* **Editor:** docked panels, gizmos with snapping, multi selection, undo for every edit, unsaved work that survives a crash, play in the editor with live inspection, asset browser with previews, command palette, profiler, render graph view, hot reload of scripts, materials and shaders, one click export of a standalone game
* **Time travel:** pause a play session, drag the timeline back, change a script, and see the same moment again with the same input. Sessions can be saved, sent around, and replayed as tests
* **Project hub:** start from a third person, first person or top down template, from Beacon Island, a small complete game, or from nothing
* **Rendering:** GPU culling with two phase occlusion, automatic detail levels, clustered lights, cached sun and lamp shadows, physically based materials, light that bounces from the sun and from lamps, screen reflections, temporal anti-aliasing and upscaling, dynamic resolution, light shafts in fog, ambient occlusion, bloom, depth of field, motion blur, eye adaptation, decals, water, transparency, up to a million particles
* **Prefabs:** instances follow their file and keep their own changes, with apply, revert and nesting
* **Animation:** skinned glTF models, shape keys, a graph editor with states, mixes, layers and events, cross fades, feet that stand on slopes and steps, heads that look and hands that reach, objects attached to bones, ragdolls, reduced update rate in the distance
* **Sequencer:** cutscenes with camera shots and blends, keys on any property, animation, sound and events
* **Terrain:** landscapes generated with erosion, sculpting and painting brushes, four blended materials, detail levels, grass and scattered plants placed by rules
* **Paths:** roads, fences, rails and routes along smooth lines that follow the ground and keep grass and plants off
* **Water:** waves that look and act the same, floating bodies, swimming characters
* **For whole games:** input actions with gamepads, menus, pausing, waiting tasks, saved progress, export to a folder
* **Navigation:** walkable ground found from the colliders in milliseconds, paths, and agents that make way for each other
* **Physics:** on all cores with the same result each time, terrain, boxes, spheres, capsules and triangle meshes, joints with motors, limits, springs and breaking force, triggers, character controller, ray casts
* **Scripts of nodes:** steps joined by wires, for those who do not write code. They become Lua, call Lua and are called by it, and light up with their values while the game runs, see [docs/script-nodes.md](docs/script-nodes.md)
* **Scripting:** Lua 5.4 with properties in the Inspector
* **Large worlds:** zones that are packed up while the camera is far away and come back as they were, in portions, without separate level files. A world of a million entities runs in 80 MB
* **Playing together:** up to 8 people, without network code in the scripts. Only input travels, as every machine computes the same world. Own keys act at once also over slow connections: a guest runs ahead and corrects itself
* **Audio:** echo and muffling measured from the level itself, streamed Ogg Vorbis music, WAV files and synthesized effects, groups with ducking, Doppler shift, mixer panel
* **Node materials:** rust, bricks, lava or a shield from patterns, pictures and math, with a picture on every node and its cost in plain numbers, see [docs/materials.md](docs/materials.md)
* **Modeling:** levels and props built in the editor, with points, edges and faces, extrude, bevel, loop cuts, cutting along a line, booleans, a material for each face, sculpting brushes, numbers that can still be changed after the click, and bones with skin, poses and clips
* **Assets:** Blender files, glTF, OBJ and common image formats, imported and compressed in the background, kept in a cache, and textures that stream only the detail in view

![Beacon Island, one of the templates](docs/images/island.jpg)

![Animation in the third person template](docs/images/animation.jpg)

## Build

Arch Linux:

```bash
sudo pacman -S --needed base-devel cmake ninja sdl2-compat vulkan-headers vulkan-icd-loader shaderc
```

Ubuntu 24.04:

```bash
sudo apt install g++ cmake ninja-build libsdl2-dev libvulkan-dev glslc
```

Then:

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
./build/orange_editor
```

The first configure downloads pinned releases of the libraries listed in `cmake/ThirdParty.cmake` and checks their hashes. A GPU with Vulkan 1.3 is required.

To get a folder that runs from anywhere: `cmake --install build --prefix orange`.

For Windows, the same sources are built on Linux with MinGW. See [Windows](docs/windows.md).

## First steps

1. Start `orange_editor` and pick a template.
2. Press the play button, or Ctrl+P. Escape gives the mouse back.
3. Drop a `.glb` or `.blend` file into the project folder and drag it from Assets into the viewport.
4. Add components in the Inspector, or press Ctrl+K and type what you want to do.
5. File, Export game. The result is a folder with a program in it. An `icon.png` in the project folder becomes the icon of its window.

| Input | Viewport |
| --- | --- |
| Right mouse + WASD | Fly |
| Middle mouse | Pan |
| Q W E R | Select, move, rotate, scale |
| F | Frame the selection |

## Performance

Measured with `orange_player --stress=100000 --benchmark --offscreen --size=1920x1080 --frames=1500` on a Radeon RX 6600, all effects on.

| 100,000 objects, 192.5 million triangles | |
| --- | --- |
| GPU time per frame | 2.76 ms median, 3.1 ms at the 99th percentile |
| CPU time to record a frame | 0.38 ms median, in the balanced power profile |
| Objects drawn | 45,783. 47,090 were out of view and 7,171 hidden behind others |
| Triangles drawn | 7.35 million |
| Shading | 1.00 times per pixel |

The templates and the sample game take between 1.9 and 3.4 ms per frame on the same card, Beacon Island with its sea, grass and forest 3.0 ms.

These numbers describe one synthetic scene on one computer. Run the command on yours.

![500 lights](docs/images/lights.jpg)

## Documentation

* [Scripting](docs/scripting.md)
* [Modeling](docs/modeling.md)
* [Bones and clips](docs/rigging.md)
* [Assets, import and streaming](docs/assets.md)
* [Sound](docs/sound.md)
* [Zones](docs/zones.md)
* [Playing together](docs/multiplayer.md)
* [Particles](docs/particles.md)
* [Prefabs](docs/prefabs.md)
* [Going back in time](docs/replay.md)
* [Animation](docs/animation.md)
* [Sequencer](docs/sequences.md)
* [Terrain](docs/terrain.md)
* [Paths](docs/paths.md)
* [Navigation](docs/navigation.md)
* [Light, camera, water and decals](docs/rendering.md)
* [Finding and fixing slow frames](docs/optimizing.md)
* [What works and what does not yet](ENGINE_STATUS.md)

## Player options

```
orange_player [project] [options]
  --scene=FILE  --size=WxH  --frames=N  --screenshot=FILE  --stats  --no-vsync
  --headless    run the simulation without a window or GPU
  --offscreen   render without a window
  --benchmark   report GPU time per pass and CPU time per system
  --record=FILE keep every input of the session
  --replay=FILE run a recorded session, and say whether it went the same way
  --budget-ms=N fail when the GPU needs longer
  --audit       check every scene and exit
```

Environment: `TPS_SHADOWS`, `TPS_SSAO`, `TPS_FOG`, `TPS_POST` (0 or 1), `TPS_TARGET_FRAME_MS`, `TPS_VK_VALIDATION`, `TPS_RANDOM_SEED`.

## Tests

```bash
ctest --test-dir build
```

This covers the simulation, renders every sample and template with the Vulkan validation layers on, and drives the editor through a scripted session.

## Source layout

| Folder | Contents |
| --- | --- |
| `engine/` | Scene, renderer, physics, animation, audio, scripting, assets |
| `editor/`, `player/` | The two programs |
| `shaders/` | GLSL, compiled at build time |
| `projects/` | Samples and templates |
| `tools/` | Texture compressor and the generators of the sample content |
| `tests/` | Test suite |
| `game/`, `demo/`, `main.cpp` | The original terminal prototype and 2D demo |

## License

MIT, see [LICENSE](LICENSE). Fonts keep their own licenses, see `resources/fonts/LICENSES.txt`.
