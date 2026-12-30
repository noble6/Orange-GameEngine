# Navigation

Add a navigation area with Create, Navigation area, and size its box around the part of the level where characters walk. When the game starts, the engine looks at every static collider in the box and finds the ground an agent of the given radius and height can stand on. Several floors above each other work.

Select the area, or turn on View, Navigation, to see that ground. The preview follows your changes.

Give a character the Nav agent component and send it somewhere:

```lua
function Guard:start()
    self.entity:go_to(self.goal)
end

function Guard:on_arrive(complete)
    -- complete is false when the goal cannot be reached and this is as near as it gets
    local next = Nav.random(self.entity.position, 20)
    if next then self.entity:go_to(next) end
end
```

An agent with a CharacterController moves through physics. One without it slides over the walkable ground, which is cheaper and right for crowds.

Agents give way to each other. Those that stand step aside for those that walk, and return.

| Function | |
| --- | --- |
| `e:go_to(point)`, `e:halt()`, `e:walking()` | Need a NavAgent |
| `Nav.path(from, to)` | List of corners and whether it leads all the way, or nil |
| `Nav.nearest(point, reach)` | Closest place to stand, or nil |
| `Nav.random(center, radius)` | A place that can be reached from center |
| `Nav.clear(from, to)` | Whether one can walk there in a straight line |
| `Nav.rebuild(center, size)` | Look at a box again after a door closed or a wall fell |

Only static colliders count. Moving bodies are not walked around.

## What it costs

Measured on a 20 thread desktop processor:

| | |
| --- | --- |
| Finding the ground, 110 x 110 m | 13 ms |
| Finding the ground, 500 x 500 m, 2.5 million cells | 170 ms |
| One path, 110 m area | 0.16 ms mean, 1.4 ms worst of 100 |
| One path, 500 m area | 0.9 ms mean, 3.9 ms worst of 100 |
| 1000 agents walking, with their scripts | 2.3 ms per tick |

Long paths are planned over tiles first and then cell by cell for the next hundred meters or so. Many requests in one tick are spread over the following ones.
