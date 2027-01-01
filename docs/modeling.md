# Modeling

Levels and props can be built in the editor. What you model is a *shape*: a `.shape` file with points, faces and materials. Everything that takes a mesh takes a shape as well, so colliders, decals, prefabs and detail levels work as they do for an imported model.

![A house made of shapes](images/house.jpg)

## Starting

Open the **Model** panel. There are three ways to begin:

* **New shape** makes a box, plane, cylinder, cone, sphere, pipe, stairs, ramp, arch, wall with a door or a room. Its size and steps stay in the panel under *Last step* until you do something else.
* **Draw it** lets you click the corners of a footprint in the viewport. Corners snap to the grid of the move tool, Ctrl turns that off. Click the first corner again, or press Enter, and it is pulled up to the height in the panel.
* **Turn into a shape** takes the mesh of the selected object, built in or imported, as long as it has no bones and less than 60,000 triangles. The model itself stays as it is.

## Parts

Tab starts and ends editing. 1, 2 and 3 switch between points, edges and faces. Click picks, Shift adds, dragging draws a box. A double click on an edge takes the whole loop, on a face everything that lies flat with it. Only what you can see is picked, unless *Pick through* is on.

What is picked moves, turns and scales with the usual tools (W, E, R). **Hold Shift when you start to drag and something new grows out of it.** For a face, the local axes point out of it.

| Key | Tool | |
|---|---|---|
| T | Extrude | Pulls faces or open edges out |
| I | Inset | A smaller face inside of a face |
| B | Bevel | Cuts edges off. The wheel adds steps, which makes them round |
| C | Loop cut | New edges around, across the picked one. The wheel adds more |
| K | Cut | Along a line that you draw, through the picked faces or through everything |
| P | Fill | Closes a hole |
| J | Connect | An edge between two points of a face |
| M | Merge | All picked points become one |
| N | Flip | Turns faces inside out |
| Backspace | Dissolve | Takes edges or points away without leaving a hole |
| Delete | Delete | Leaves a hole |
| Ctrl+D | Duplicate | Copies faces |

Extrude, inset, bevel and loop cut follow the mouse. A click ends them, a right click or Escape takes them back. Afterwards their numbers can still be changed under *Last step*, and everything together is one step to undo.

The panel and the Model menu have more: subdivide, bridge, flatten, put points on the grid, separate faces into an object of their own, mirror, weld, and make the whole shape rounder.

## Sculpting

**Sculpt** in the Model panel, or V, turns the mouse into a brush that pushes and pulls the surface. It needs many faces to work with: *Finer everywhere* makes four of each, *Rounder* does that and softens the shape, and *Finer with the brush* does it only where you paint.

| Brush | |
|---|---|
| Raise | Out along the surface |
| Inflate | Every point along its own normal |
| Smooth | Evens out |
| Flatten | Into one plane |
| Pinch | Pulls together, for edges and folds |
| Grab | Takes what is under the brush along |

Shift does the opposite, Ctrl smooths with any brush, and [ and ] change the size. *Both sides alike* repeats everything on the other side of the middle. Only the surface that you touch moves, so the back of a thin wall stays as it is. A stroke is one step to undo.

A touch costs what the brush covers. With 98,000 faces and 2,600 points under the brush that is 5 ms on an i9-10900K. Detail levels are made when you stop sculpting.

## Cutting one object out of another

Select the objects, last the one that stays, and use **Combine**, **Subtract** or **Keep shared**. That is how windows get into walls. All of them have to be closed: the panel says so if a shape has open edges. What is cut open gets the material of the object that was cut.

## Materials and pictures

Pick faces and choose a material, or drop one from the Assets panel on a face. The first material is the one of the object, so two objects can show the same shape in different ways. Every further material is one more draw call, like another object.

Pictures lie on a shape by size: one repeat per meter of the object's own space, whatever you do to the faces. *Repeat*, *Shift* and *Turn* change that for the picked faces, *Fit* lays the picture over them once.

**Unwrap**, under *One picture around it*, lays all faces out flat next to each other, as large as they are, so that one painted picture fits around the whole shape. It cuts where the surface turns away by more than *Cut above*, and along the edges that are picked. The panel shows the result over the picture of the material. A shape with 384 faces takes less than a millisecond, one with 98,000 about 1.5 s.

**Arrange...** opens the *Picture layout* panel, where the pieces can be laid out by hand:

* Click a piece to pick it, Shift adds or takes away, Alt picks a single face. Drag over free space to pick all pieces inside the box. What is picked here is picked in the viewport as well.
* Drag a piece to move it (Shift: only along one direction). The squares around it scale it, and the corners keep its proportions unless Shift is held. The round handle turns it.
* *Snap* goes to steps of 1/16 and turns by 15 degrees. Ctrl does the opposite while it is held.
* *Points* moves single corners. Corners in the same place of the picture move together.
* *Strain* colors the faces: blue shows the picture larger than the rest, red smaller or pulled to one side.
* *Pack* lays all pieces next to each other again with the same grain, and leaves how they are cut.
* *Save lines* writes the layout as a PNG with a clear ground into `textures/`, to paint below the lines in another program.
* The wheel zooms, the right or middle button moves the view, F shows what is picked.

If an object was scaled, **Apply scale** makes the scale part of the shape and the pictures keep their size.

## Out to Blender and other programs

**File, Save as model** writes what is selected, or the whole scene if nothing is, as a `.glb` file: the tree of objects, meshes in full detail, materials and their pictures, and characters with their bones, skin and clips. Blender opens it with File, Import, glTF. What is used several times is stored once.

Some things have no place in such a file, and the console names them: the nodes of a material (its plain values are written), pictures that lie in world space (they lie by the corners of the mesh instead), painted ground. Shape keys, lights, cameras and scripts are not written.

## Good to know

* Copies of an object show the same shape and change together. **Make its own** ends that.
* Shapes are saved with the scene, and kept with it in case of a crash. A new shape that no object uses any more gets no file.
* Detail levels are made when you let go of the mouse, so dragging stays quick.
* Edges smoother than *Smooth below* look round, others stay sharp.
* Shapes can have [bones and clips](rigging.md). Detailed characters are still easier to make in Blender, [whose files open directly](assets.md).
