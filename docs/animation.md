# Animation

Import a `.glb` or `.gltf` with a skeleton and drop it into the scene. The object gets an Animator, which plays one clip, cross fades when a script calls `e:play("Run")`, or follows a graph.

## Graphs

A graph is an `.anim` file. Create one from the Animation panel with an animated object selected: it starts with a state for every clip. Several objects can share a graph, and any model with the same clip names can use it.

| Part | What it does |
| --- | --- |
| Parameter | A number that scripts set, such as `speed`. A trigger is set once and goes back to zero when a transition used it |
| State | Plays a clip, or mixes several by a parameter: walking at 1.5 and running at 5.6 gives everything in between, with the steps kept in time |
| Transition | Leads to another state when all its conditions hold, after a part of the clip, or both. Transitions from Any state count everywhere |
| Event | Calls `on_animation(name)` in the script of the object or of its parent when the state gets to that point |
| Layer | Adds a second set of states for a part of the body, such as an arm that waves while the legs run. A state without a clip leaves the layers below alone |

Transitions can be interrupted at any time. The new one starts from the pose the character is in, so nothing jumps.

While an object that uses the graph is selected, the panel shows which state it is in, and the values can be changed by hand to try it out, with or without the game running. Edits apply at once. Undo, delete and save mean the graph while its panel has the focus.

```lua
function Player:update(dt)
  self.body:animate("speed", speed)
  self.body:animate("grounded", self.entity.grounded)
  if Input.pressed("space") then self.body:animate("jump") end
end

function Player:on_animation(event)
  if event == "step" then Audio.play("sounds/step.wav") end
end
```

The Third Person template comes with a finished graph.
