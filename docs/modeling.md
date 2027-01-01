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

## Cutting one object out of another

Select the objects, last the one that stays, and use **Combine**, **Subtract** or **Keep shared**. That is how windows get into walls. All of them have to be closed: the panel says so if a shape has open edges. What is cut open gets the material of the object that was cut.

## Materials and pictures

Pick faces and choose a material, or drop one from the Assets panel on a face. The first material is the one of the object, so two objects can show the same shape in different ways. Every further material is one more draw call, like another object.

Pictures lie on a shape by size: one repeat per meter of the object's own space, whatever you do to the faces. *Repeat*, *Shift* and *Turn* change that for the picked faces, *Fit* lays the picture over them once. If an object was scaled, **Apply scale** makes the scale part of the shape and the pictures keep their size.

## Good to know

* Copies of an object show the same shape and change together. **Make its own** ends that.
* Shapes are saved with the scene, and kept with it in case of a crash. A new shape that no object uses any more gets no file.
* Detail levels are made when you let go of the mouse, so dragging stays quick.
* Edges smoother than *Smooth below* look round, others stay sharp.
* There is no sculpting, no rigging and no unwrapping by hand. For characters use Blender: [its files open directly](assets.md).
