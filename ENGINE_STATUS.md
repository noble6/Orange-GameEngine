# Engine status, version 3.0

Linux, Windows and Vulkan 1.3. Developed on Arch based systems with RADV, tested in CI on Ubuntu 24.04 with lavapipe. The Windows build is made on Linux and tested with Wine. Nobody has tried it on a real Windows yet.

## Working

| Area | State |
| --- | --- |
| Editor | Hierarchy, Inspector, Assets, Material, Environment, Terrain, Animation graph, Sequencer, Input, Console, Profiler, Render Graph, Optimizer, project hub, undo for every edit, play in editor, going back in a play session, export |
| Rendering | GPU culling, detail levels, clustered lights, cached sun and lamp shadows, bounced light from sun, sky and lamps, also by small things that are on the screen, screen reflections, temporal anti-aliasing and upscaling, dynamic resolution, light in fog, ambient occlusion, bloom, depth of field, motion blur, eye adaptation, decals, water, transparency, particles |
| Worlds | Terrain with erosion, sculpting and painting, grass, scattered plants, paths with roads and fences, water with waves that physics uses |
| Animation | glTF skinning, shape keys, graphs with states, mixes, layers and events, cross fades, attachments to bones, feet, head and hands fitted to the world, ragdolls, sequences |
| Prefabs | Linked instances with changes of their own, nesting, apply and revert |
| Physics | Boxes, spheres, capsules, triangle meshes, terrain, joints with motors, limits and springs, triggers, sleeping, floating, character controller, rays |
| Navigation | Walkable ground from colliders, paths, agents that avoid each other |
| Scripting | Lua 5.4 with hot reload, scripts of nodes that become Lua and show live values, input actions, menus, tasks, saved progress |
| Large worlds | Zones that come and go with the camera and keep their state. Scenes are read in pieces, and what is far away takes 30 bytes per entity |
| Playing together | Up to 8 players by exchanging input only, finding games in the local network, a relay with codes and a list for the internet, joining late, adapting to the connection, encryption and passwords, shots judged by what the shooter saw, guests run ahead and go back where the others did something else |
| Audio | Echo and muffling from the colliders, streamed Ogg Vorbis, WAV files, synthesized effects, groups, ducking, limiter |
| Node materials | 42 kinds of nodes for patterns, pictures, time and math, pictures of every step, a shader for each graph made in the background, holes, see-through and glowing surfaces, undo, ordinary materials turned into nodes |
| Modeling | Shapes as files: points, edges, faces, extrude, inset, bevel, loop cut, cut along a line, bridge, fill, dissolve, subdivide, smooth, mirror, drawn footprints, booleans, materials and picture placement per face, any plain mesh as a start, sculpting brushes, unwrapping with a layout that can be arranged by hand, undo, collision, detail levels |
| Bones | Placed in the editor or as a whole skeleton, skin shared out by itself and painted, poses by pulling hands and feet, clips with keys, mirrored poses, the same graphs, ragdolls and attachments as imported characters |
| Assets | Blender files (through an installed Blender), glTF with Draco and meshoptimizer compression, OBJ, PNG, JPEG, TGA, any selection or scene written as glTF for other programs, import in the background with a cache, BC4, BC5 and BC7 compression, texture streaming with a memory budget |
| Checks | Unit tests, render tests with validation layers, editor self test, scene checks, GPU budgets |

## Not there yet

* A macOS build
* Ray tracing hardware is not used. Light from things that are both small and not on the screen is missing

## The original prototype

`third_person_shooter` (terminal) and `tps_playable_demo` (2D) still build and run. They are kept as a reference and share the render graph with the engine.
