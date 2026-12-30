# Scripting

Scripts are Lua 5.4 files attached to entities with a Script component. A script returns a table. Saving the file while the game runs reloads it and keeps the state of every instance.

```lua
local Door = {
  properties = { speed = 90, open_angle = 80 },   -- shown and edited in the Inspector
}

function Door:start() self.angle = 0 end

function Door:update(dt)                          -- 60 times per second, always
  local target = self.open and self.open_angle or 0
  self.angle = math.lerp(self.angle, target, 0.1)
  self.entity.rotation = vec3(0, self.angle, 0)
end

function Door:on_trigger_enter(other) self.open = true end
function Door:on_trigger_exit(other) self.open = false end

return Door
```

`update` runs on the fixed simulation step, so the same input gives the same result at any frame rate. `math.random` is seeded by the engine, set `TPS_RANDOM_SEED` to choose the seed. Files and processes are not reachable from scripts.

## Callbacks

| Function | When |
| --- | --- |
| `start()` | Once, before the first update |
| `update(dt)` | Every tick, `dt` is 1/60 |
| `on_collision(other)` | Two solid bodies start touching |
| `on_animation(name)` | An event in an [animation graph](animation.md) is passed |
| `on_trigger_enter(other)`, `on_trigger_exit(other)` | A body enters or leaves a trigger collider |

## Entities

Properties: `name`, `active`, `position`, `rotation` (degrees), `scale`, `velocity`, and read only `world_position`, `forward`, `right`, `up`, `parent`, `grounded`, `valid`.

| Method | Effect |
| --- | --- |
| `e:get("Light")` | The component, or nil. Fields have the names used in scene files: `e:get("Light").intensity = 3` |
| `e:add("RigidBody")` | Adds a component and returns it |
| `e:script()` | The script table of another entity |
| `e:children()`, `e:find_child(name)` | Hierarchy |
| `e:destroy()` | Removes the entity and its children |
| `e:move(velocity)` | Moves a CharacterController for this tick. Set `velocity.y` to jump |
| `e:impulse(vec, point)` | Pushes a rigid body, at a world point if given |
| `e:spin(vec)` | Sets the angular velocity |
| `e:look_at(point)` | Turns -Z towards a world point |
| `e:play(clip, fade)` | Cross fades an Animator to a clip |
| `e:animate(name, value)` | Sets a parameter of its [animation graph](animation.md). Without a value it sets 1, which fires a trigger |
| `e:animation_state(layer)` | Name of the current state in the graph |
| `e:animation_done()` | True when a clip that does not loop has ended |
| `e:bone(name)` | World position and rotation of a bone |
| `e:restart_particles()` | Starts an emitter again |

## Global tables

| Table | Functions |
| --- | --- |
| `Scene` | `find(name)`, `create(name)`, `instantiate(prefab, position, rotation)`, `load(scene)`, `with(component)` |
| `Input` | `key(name)`, `pressed(name)`, `button(n)`, `button_pressed(n)`, `mouse()`, `wheel()`, `axis(name)`, `lock_mouse(on)` |
| `Physics` | `raycast(origin, direction, distance, ignore)` returns `{entity, point, normal, distance}` or nil, `overlap_sphere(center, radius)` |
| `Nav` | Paths and places to stand, see [navigation](navigation.md) |
| `Terrain` | `ground(x, z)` returns height, normal and layer (1 to 4), or nil |
| `Audio` | `play(file, {volume, pitch, position, range})` |
| `UI` | `text(x, y, text, size, color, align)`, `rect(x, y, w, h, color, rounding)`, `size()` |
| `Debug` | `line(from, to, color)` |
| `Time` | `scale(value)`, `now()` |
| `Game` | `quit()` |

`vec3(x, y, z)` supports arithmetic, `:length()` and `:normalized()`. `math.clamp`, `math.lerp` and `math.angle_lerp` are added to the standard library.

Axes: `horizontal` and `vertical` combine WASD, the arrow keys and the left stick. `look_x` and `look_y` read the right stick.
