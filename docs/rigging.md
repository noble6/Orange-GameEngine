# Bones and clips

Shapes that you model can have bones and move. Bones, the skin they hold and the clips they play are part of the `.shape` file. To the rest of the engine such a shape is the same as a character from Blender: [animation graphs](animation.md), ragdolls, feet on slopes, heads that look and objects that hang on a bone all work with it.

## Placing bones

Select a shape and open *Bones* in the **Model** panel.

* **A skeleton** adds the usual 21 bones of somebody who stands upright and looks along -Z, as large as the shape. Their names are the ones that feet and heads are found by.
* **One bone** is a start for everything else, such as a tail, a lid or a crane.

Either one gives the object an Animator, if it has none. Then, with **Place**:

* Drag the ends of bones where they belong. What hangs together stays together. Dragging a bone in its middle moves all of it, and the usual tools (W, E, R) work as well.
* Hold Shift and drag an end: a new bone grows out of it.
* *Both sides alike* moves the bone with the name of the other side too. `LeftHand` and `RightHand`, `hand.L` and `hand.R`, and `hand_l` and `hand_r` are such names.
* *Mirror* makes the bones of the other side, *Split* puts two bones in a row where there was one, and Delete removes one.

## Skin

Which bone holds which part is found out when bones are added, and again with **Share out the skin**. Do that after the bones are in place. It works like warmth that spreads from each bone to the skin that it can see from inside, and then along the surface. So an arm that hangs next to the body does not stick to it. A shape with 24,000 points and 21 bones takes about 0.3 s on a ten core processor.

**Skin** shows how much the picked bone holds, from blue for nothing to red for all, and lets you paint it. Shift does the opposite, Ctrl evens out, Alt and a click take the bone that holds that place. One side can be copied to the other. Four bones at most hold a point, and their shares always add up to one.

Modeling can go on afterwards. New points take the shares that the surface had there, and *Mirror* gives the new half to the bones of the other side.

## Poses and clips

**Pose** moves the bones. Drag a hand or a foot and the two bones above it bend along; *Follow* says how many. E turns a bone. A pose can be copied, and pasted the other way around for the second half of a step.

Without a clip a pose is only tried out. The **Clips** panel keeps poses as keys:

* **New** begins a clip with the pose that is shown. From then on every change of the pose becomes a key where the orange line stands.
* Drag keys to another time, the ones in the row *All bones* together. Keys snap to 1/30 s unless Ctrl is held.
* *Loop* lets the last key go over into the first one. *Smooth* goes through the keys in curves that never swing further than the keys do.
* Hold Ctrl when you let go of the length and the keys are spread over the new one.
* **Play it in the game** makes the Animator play the clip. To choose between clips, make an animation graph in the Animation panel.

Everything can be undone. Nothing of this costs more in a game than an imported character, because it ends up as the same data.

## Good to know

* While parts are edited the shape stands as it was modeled.
* A mesh collider keeps the shape at rest. Use a capsule for somebody who moves.
* **Save as model** writes bones, skin and clips, so that a start made here can go on in Blender.
