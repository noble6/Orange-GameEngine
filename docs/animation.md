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

## Limbs: feet, head and hands

![The same pose with and without Limbs](images/limbs.jpg)

Clips are made for a flat floor and an empty room. Add the **Limbs** component beside the Animator and the pose is fitted to the world:

* **Feet** stand on slopes and steps. The hips come down until the lower foot has ground, and soles tilt with it. In the air, in water and as a ragdoll the feet are left alone.
* **Look At** names an entity that the head follows, within Look Angle. What is behind is ignored.
* **Hands** reach for a point when a script says so.

```lua
Limbs.look(entity, enemy)                          -- or a point, or nil to look ahead
Limbs.reach(entity, "Hand.R", door.position, 0.3)  -- over 0.3 seconds. Call it again to move the point
Limbs.reach(entity, "Hand.R", nil, 0.3)            -- let go
```

Feet and head are found by their names in the usual exports, such as `Foot.L`, `LeftFoot` or `mixamorig:Head`. Otherwise choose the bones in the component. The origin of the model has to be between its feet, at the height of the soles.

A character costs about 5 microseconds per tick. It only changes the picture. Where a character is, and whether it stands, is up to the simulation as before.

## Ragdolls

```lua
Ragdoll.start(entity, {velocity = vec3(0, 2, -5), mass = 70})
Ragdoll.stop(entity, 0.7)          -- blends back into the animation over 0.7 seconds
Ragdoll.active(entity)
Ragdoll.part(entity, "Head"):impulse(vec3(0, 0, -20))
Ragdoll.owner(hit.entity)          -- whose arm a ray has hit
```

Any animated character can go limp, there is nothing to set up. The parts get their size from the skin. How far each joint bends is taken from the clips of the character: a knee that only ever bends backwards will not bend forwards in a fall. So a character with a few lively clips falls better than one that only stands.

`entity` is the character, or its model. The parts go on moving as the animation did, plus `velocity`. While it lies there, a CharacterController follows the body, so cameras and scripts on it keep working. The parts are ordinary bodies: they float, set off triggers and go to sleep.

Ball joints of your own can use the same limits: Limited, Swing, the two twist angles and Friction.

## Shape keys

Faces, muscles and everything else that changes its form without bones. Make shape keys in Blender, and the object arrives with a **ShapeKeys** component that has a slider from 0 to 1 for each. Clips that animate shape keys play with the others, and graphs mix them like bones. The sliders are added to what the clip says, so a script can make a talking character smile:

```lua
function Script:update(dt)
  local face = self.entity:get("ShapeKeys")
  face.Smile = math.min(1, face.Smile + dt)
end
```

The Sequencer can animate them too, as values of the component. An object made of several materials has one component that counts for all of its parts.
