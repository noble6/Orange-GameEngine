# Zones: large worlds in one scene

Put everything that belongs together, such as a house with its rooms, furniture and people, below one entity, and add a **Zone** to it. While the game runs, its contents are only there when the camera is nearer than **Distance** to the box around them. With several players, any of their cameras counts. Otherwise they are packed up: no bodies, scripts, sounds or instances, and no work per tick.

There are no level files to split and nothing to load by hand. In the editor the whole world is there, and the zone draws its box and its reach when it is selected.

* Contents come and go in small portions, at most about 48 entities per tick, the nearest zone first. Whoever is put right into a zone finds all of it there with the next tick.
* What leaves comes back as it was: moved furniture stays moved, and what was destroyed stays destroyed. Bodies come back at rest.
* A script starts again when its zone comes back. If it has something to remember, it says so:

```lua
function Door:start(kept)
  self.open = kept and kept.open or false
end

function Door:pack()
  return { open = self.open }
end
```

* Each direct child of the zone is one portion and comes in one piece. Keep things that are connected by joints below one child.
* `Scene.find` does not find what is packed. Keep the player, the camera and the rules of the game outside of zones.
* Whatever walks out of its zone still goes with it.
* Navigation knows the ground in all zones, packed or not. `Nav.rebuild` looks at what is there, so only use it near the camera.
* A zone in a zone does nothing by itself.

It depends only on the game and never on how fast a disk is, so [recordings](replay.md) replay the same.

Measured with 39,803 entities in 200 blocks, 1,600 of them walking characters, driving through at 25 m/s in 1920 x 1080 on a Core i9-10900K and a Radeon RX 6600:

| | Everything at once | With zones of 120 m |
| --- | --- | --- |
| Tick | 21.8 ms | 2.0 ms |
| Frame, median | 22.7 ms | 2.2 ms |
| Frame, 99th percentile | 24.9 ms | 3.1 ms |
| Entities at a time | 39,803 | about 4,400 |

The fast version also shows less: beyond the distance there is nothing. Choose it so that fog or hills hide the border.

## Worlds with a million things

A game reads its scene a few thousand entities at a time and packs every zone as soon as it is complete. So what is far away is never in memory as a whole, and a packed entity takes about 30 bytes instead of 700. Measured on the same computer, with boxes in rooms in houses, every second one with a collider and every tenth a body:

| | 104,401 entities, all read first | 104,401 | 1,044,001 |
| --- | --- | --- | --- |
| Memory at most | 666 MB | 33 MB | 76 MB |
| Reading the file | 1.3 s | 1.6 s | 9.8 s |
| Starting | 693 ms | 7 ms | 7 ms |
| Tick | 0.54 ms | 0.51 ms | 1.32 ms |
| Longest tick of 600 | 34.9 ms | 2.7 ms | 1.7 ms |

This needs nothing from you, but a few things need all of a scene at once: the editor, a **NavArea**, hosting and recording from the command line, and a scene file that was not written by the editor and names children before their parents. Then all of it is read first, and zones are packed after that.
