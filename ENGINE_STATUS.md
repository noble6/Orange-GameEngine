# Engine status, version 3.0

Linux and Vulkan 1.3. Developed on Arch based systems with RADV, tested in CI on Ubuntu 24.04 with lavapipe.

## Working

| Area | State |
| --- | --- |
| Editor | Hierarchy, Inspector, Assets, Material, Environment, Console, Profiler, Render Graph, Optimizer, project hub, undo for every edit, play in editor, export |
| Rendering | GPU culling, detail levels, clustered lights, sun and lamp shadows, ambient occlusion, bloom, fog, transparency, particles |
| Animation | glTF skinning, clips, cross fades, attachments to bones |
| Physics | Boxes, spheres, capsules, triangle meshes, joints, triggers, sleeping, character controller, rays |
| Scripting | Lua 5.4 with hot reload |
| Audio | Mixer with positions, WAV files and synthesized effects |
| Assets | glTF, OBJ, PNG, JPEG, TGA, BC4, BC5 and BC7 compression |
| Checks | Unit tests, render tests with validation layers, editor self test, scene checks, GPU budgets |

## Not there yet

* Windows and macOS builds
* Node based material editor and visual scripting. Materials are parameter files, logic is Lua
* Animation state machines, blend trees and inverse kinematics
* Global illumination, reflections beyond the sky, ray tracing
* Terrain sculpting and streaming of large worlds
* Navigation meshes
* Networking
* Prefab instances are copies. Editing a prefab file does not change copies already placed

## The original prototype

`third_person_shooter` (terminal) and `tps_playable_demo` (2D) still build and run. They are kept as a reference and share the render graph with the engine.
