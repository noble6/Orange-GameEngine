# Paths: roads, fences, rails and routes

A **Path** is a smooth line through its children. Every child is a point, so moving, copying, undo, prefabs and scripts work on points as on everything else.

![A road with fences along one path](images/path.jpg)

Create, Path makes one with four points. Create, Road and Create, Fence make one with something on it. Select a point and press Shift+P to add another behind it: halfway to the next point, or going on from the last one.

| Property | Meaning |
| --- | --- |
| Closed | The end leads back to the start |
| On ground | Road and things stand on the terrain, whatever the height of the points. Turn it off for bridges and rails |
| Thing, Material | A prefab, a model or a mesh, repeated along the path. Its -Z side looks along it |
| Spacing | Meters from one to the next. Adjusted a little, so that the last one is at the end |
| Join | Each thing reaches to the next, for fences, walls and rails. It should be as long as the spacing, along Z |
| Side, Turn | Beside the line in meters, and turned in degrees. Two paths with the same points and another side make two fences |
| Width, Surface | A road of this width with this material. The texture runs along it |
| Lift | How far the road lies above the ground |
| Solid | Colliders for the road and the things |

Grass and scattered plants keep off roads that lie on the ground. The things and the road are made by the engine and not saved with the scene.

## In scripts

```lua
function Train:start()
  self.track = Scene.find("Track")
  self.d = 0
end

function Train:update(dt)
  self.d = self.d + 8 * dt                          -- meters, so the speed is even
  local at, forward = Path.at(self.track, self.d)   -- a place and a direction
  self.entity.position = at
  self.entity.rotation = vec3(0, math.deg(math.atan(-forward.x, -forward.z)), 0)
end
```

`Path.length(path)` is its length in meters. `Path.nearest(path, point)` returns how far along the nearest place is, and that place: for a camera that follows on a rail, a guard who returns to the route, or the order in a race. Distances beyond the end of a closed path go around, others stay at the end.
