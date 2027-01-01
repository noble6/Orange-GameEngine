# Engine status, version 3.0

Linux and Vulkan 1.3. Developed on Arch based systems with RADV, tested in CI on Ubuntu 24.04 with lavapipe.

## Working

| Area | State |
| --- | --- |
| Editor | Hierarchy, Inspector, Assets, Material, Environment, Terrain, Animation graph, Sequencer, Input, Console, Profiler, Render Graph, Optimizer, project hub, undo for every edit, play in editor, going back in a play session, export |
| Rendering | GPU culling, detail levels, clustered lights, cached sun and lamp shadows, bounced light from sun, sky and lamps, screen reflections, temporal anti-aliasing and upscaling, dynamic resolution, light in fog, ambient occlusion, bloom, depth of field, motion blur, eye adaptation, decals, water, transparency, particles |
| Worlds | Terrain with erosion, sculpting and painting, grass, scattered plants, paths with roads and fences, water with waves that physics uses |
| Animation | glTF skinning, shape keys, graphs with states, mixes, layers and events, cross fades, attachments to bones, feet, head and hands fitted to the world, ragdolls, sequences |
| Prefabs | Linked instances with changes of their own, nesting, apply and revert |
| Physics | Boxes, spheres, capsules, triangle meshes, terrain, joints with motors, limits and springs, triggers, sleeping, floating, character controller, rays |
| Navigation | Walkable ground from colliders, paths, agents that avoid each other |
| Scripting | Lua 5.4 with hot reload, scripts of nodes that become Lua and show live values, input actions, menus, tasks, saved progress |
| Large worlds | Zones that come and go with the camera and keep their state |
| Playing together | Up to 8 players by exchanging input only, finding games in the local network, joining late, adapting to the connection, guests run ahead and go back where the others did something else |
| Audio | Echo and muffling from the colliders, streamed Ogg Vorbis, WAV files, synthesized effects, groups, ducking, limiter |
| Node materials | 42 kinds of nodes for patterns, pictures, time and math, pictures of every step, a shader for each graph made in the background, holes, see-through and glowing surfaces, undo, ordinary materials turned into nodes |
| Modeling | Shapes as files: points, edges, faces, extrude, inset, bevel, loop cut, cut along a line, bridge, fill, dissolve, subdivide, smooth, mirror, drawn footprints, booleans, materials and picture placement per face, any plain mesh as a start, sculpting brushes, unwrapping, undo, collision, detail levels |
| Assets | Blender files (through an installed Blender), glTF with Draco and meshoptimizer compression, OBJ, PNG, JPEG, TGA, any selection or scene written as glTF for other programs, import in the background with a cache, BC4, BC5 and BC7 compression, texture streaming with a memory budget |
| Checks | Unit tests, render tests with validation layers, editor self test, scene checks, GPU budgets |

## Not there yet

* Windows and macOS builds
* Bounced light in fine detail: it is kept in cells, so small things take no part. Ray tracing hardware is not used
* Worlds whose entities do not fit into memory. Zones save the work, and textures are streamed
* Encryption of games over the network, finding other players outside of the local network, judging hits by what the shooter saw
* Rigging, and moving the pieces of an unwrapped picture by hand. Those are for Blender, whose files open directly

## The original prototype

`third_person_shooter` (terminal) and `tps_playable_demo` (2D) still build and run. They are kept as a reference and share the render graph with the engine.
