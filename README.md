# Orange Engine

A game engine and editor for Linux, written in C++20 and Vulkan, that treats performance as a feature you can see and control. Build scenes in the editor, script them in Lua, and know what every effect costs before you ship it.

![The editor with a scene open](docs/images/editor.jpg)

## What makes it different

**It measures instead of guessing.** The Optimizer switches each render feature off and on in the scene you have open and shows what the GPU timers gain. Set a budget in milliseconds and it applies the least visible savings until the frame fits.

![The Optimizer panel](docs/images/optimizer.jpg)

**It finds waste and fixes it.** Scene checks catch missing files, lamps that reach further than they shine, invisible shadows, duplicate materials and uncompressed textures. Most findings have a fix button, and each fix is an undo step.

**It keeps you honest later.** The same checks and budgets run from the command line, so a build can fail when a scene breaks or gets too slow.

**The simulation is deterministic.** Game logic and physics run at a fixed 60 Hz. The same input gives the same result at any frame rate.

## Features

* **Editor:** docked panels, gizmos with snapping, multi selection, undo for every edit, play in the editor with live inspection, asset browser with previews, command palette, profiler, render graph view, hot reload of scripts, materials and shaders, one click export of a standalone game
* **Project hub:** start from a third person, first person or top down template, or from nothing
* **Rendering:** GPU culling with two phase occlusion, automatic detail levels, clustered lights, cascaded sun shadows, cached lamp shadows, physically based materials, ambient occlusion, bloom, fog, transparency, particles
* **Prefabs:** instances follow their file and keep their own changes, with apply, revert and nesting
* **Animation:** skinned glTF models, a graph editor with states, mixes, layers and events, cross fades, objects attached to bones, reduced update rate in the distance
* **Terrain:** landscapes generated with erosion, sculpting and painting brushes, four blended materials, detail levels
* **For whole games:** input actions with gamepads, menus, pausing, waiting tasks, saved progress, export to a folder
* **Navigation:** walkable ground found from the colliders in milliseconds, paths, and agents that make way for each other
* **Physics:** terrain, boxes, spheres, capsules and triangle meshes, joints with motors, limits, springs and breaking force, triggers, character controller, ray casts
* **Scripting:** Lua 5.4 with properties in the Inspector
* **Audio:** positional mixer, WAV files, synthesized effects
* **Assets:** glTF, OBJ and common image formats, BC4, BC5 and BC7 texture compressor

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

## First steps

1. Start `orange_editor` and pick a template.
2. Press the play button, or Ctrl+P. Escape gives the mouse back.
3. Drop a `.glb` file into the project folder and drag it from Assets into the viewport.
4. Add components in the Inspector, or press Ctrl+K and type what you want to do.
5. File, Export game. The result is a folder with a program in it.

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
| GPU time per frame | 3.16 ms median, 3.3 ms at the 99th percentile |
| CPU time to record a frame | 0.07 ms median |
| Objects drawn | 45,448. 47,090 were out of view and 7,463 hidden behind others |
| Triangles drawn | 7.27 million |
| Shading | 1.00 times per pixel |

The templates and the sample game take about 1.5 ms per frame on the same card.

These numbers describe one synthetic scene on one computer. Run the command on yours.

![500 lights](docs/images/lights.jpg)

## Documentation

* [Scripting](docs/scripting.md)
* [Prefabs](docs/prefabs.md)
* [Animation](docs/animation.md)
* [Terrain](docs/terrain.md)
* [Navigation](docs/navigation.md)
* [Finding and fixing slow frames](docs/optimizing.md)
* [What works and what does not yet](ENGINE_STATUS.md)

## Player options

```
orange_player [project] [options]
  --scene=FILE  --size=WxH  --frames=N  --screenshot=FILE  --stats  --no-vsync
  --headless    run the simulation without a window or GPU
  --offscreen   render without a window
  --benchmark   report GPU time per pass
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
