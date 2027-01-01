# Scripting

Scripts are Lua 5.4 files attached to entities with a Script component. A script returns a table. Saving the file while the game runs reloads it and keeps the state of every instance. Scripts can also be [made of nodes](script-nodes.md), and both kinds work together.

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
| `gui(dt)` | Every tick after `update`, and also while the game is paused. For menus |
| `on_arrive(complete)` | A Nav agent came to its goal, see [navigation](navigation.md) |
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
| `Scene` | `find(name)`, `create(name)`, `instantiate(prefab, position, rotation)`, `load(scene)`, `with(component)`, `camera()`, `players()`, `decal(material, point, normal, {size, depth, angle, life, fade, opacity, order, on})` |
| `Input` | `key(name)`, `pressed(name)`, `button(n)`, `button_pressed(n)`, `mouse()`, `wheel()`, `axis(name)`, `lock_mouse(on)`, `cursor()`, `player()`, and actions, see below |
| `Physics` | `raycast(origin, direction, distance, ignore)` returns `{entity, point, normal, distance}` or nil, `aim(...)` is the same for shots at [other players](multiplayer.md), `overlap_sphere(center, radius)` |
| `Nav` | Paths and places to stand, see [navigation](navigation.md) |
| `Terrain` | `ground(x, z)` returns height, normal and layer (1 to 4), or nil |
| `Path` | `at(e, distance)`, `length(e)`, `nearest(e, point)`, see [paths](paths.md) |
| `Limbs` | `look(e, point or entity)`, `reach(e, bone, point, seconds)`, see [animation](animation.md#limbs-feet-head-and-hands) |
| `Ragdoll` | `start(e, options)`, `stop(e, seconds)`, `active(e)`, `part(e, bone)`, `owner(part)`, see [animation](animation.md#ragdolls) |
| `Sequence` | `play(e, from)`, `stop(e)`, `skip(e)`, `time(e)`, see [sequences](sequences.md) |
| `Water` | `height(x, z)` returns the height of the waves and their normal, or nil. `depth(point)` is how far under water a point is |
| `Task` | Functions that wait, see below |
| `Save` | `get(name, default)`, `set(name, value)`, `clear()` |
| `Audio` | `play(file, options)`, `stop(sound, seconds)`, `change(sound, volume, pitch, seconds)`, `music(file, {volume, fade})`, `volume(group, value)`, see [sound](sound.md) |
| `UI` | `text(x, y, text, size, color, align)`, `rect(x, y, w, h, color, rounding)`, `image(x, y, w, h, file, color, rounding)`, `size()`, and menus, see below |
| `Debug` | `line(from, to, color)` |
| `Time` | `scale(value)`, `now()` |
| `Game` | `quit()`, `pause(on)`, `host(scene, port)`, `join(address, port)`, `leave()`, `trouble()`, see [playing together](multiplayer.md) |

`vec3(x, y, z)` supports arithmetic, `:length()` and `:normalized()`. `math.clamp`, `math.lerp` and `math.angle_lerp` are added to the standard library.

Axes: `horizontal` and `vertical` combine WASD, the arrow keys and the left stick. `look_x` and `look_y` read the right stick.

## Actions

Window, Input gives names to the things a player can do and says which keys, mouse buttons and gamepad controls trigger them.

```lua
if Input.action_pressed("jump") then ... end      -- in the tick it went down
local held, strength = Input.action("fire")       -- strength is 0 to 1 for the triggers of a gamepad
Input.bind("jump", {"J", "pad b"})                -- for a screen that changes controls
Input.last_pressed()                              -- the control that just went down, or nil
Input.pad_used()                                  -- true while the player holds a gamepad, for hints on screen
```

A project that binds Escape gets that key. Otherwise Escape releases the mouse and then closes the game.

## Waiting

```lua
Task.run(function()
  door:open()
  Task.wait(2)                                    -- seconds of game time
  Task.tween(0.5, function(t) lamp.scale = vec3(t) end, "back")
  Task.wait_until(function() return self.key_found end)
  door:close()
end)
```

Curves for `tween`: linear, smooth, in, out, back, bounce. A task ends with the entity whose script started it. `Task.cancel(task)` ends it early.

## Menus

```lua
function Menu:gui()
  if Input.action_pressed("menu") then Game.pause(not Game.pause()) end
  if not Game.pause() then return end
  Input.lock_mouse(false)
  if UI.button(540, 300, 200, 44, "Continue") then Game.pause(false) end
  self.music = UI.toggle(540, 352, 200, 44, "Music", self.music)
  Audio.volume((UI.slider(540, 404, 200, 44, "Volume", Audio.volume())))
end
```

`UI.field(x, y, w, h, label, text, most)` is a line to write in. It returns the text and whether Enter was pressed.

The screen is always 720 units high. Mouse, arrow keys with Enter, and gamepad all work without further code. `UI.style` holds the colors, `UI.hovered()` tells whether the mouse is over a control.

## Saved progress

`Save.set` keeps numbers, texts, booleans, vectors and tables of them between runs, one file per project in the user's data folder. `Save.get` returns a copy. The editor uses its own file, Game, Forget saved progress clears it.
