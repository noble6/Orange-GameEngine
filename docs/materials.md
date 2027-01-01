# Materials

A material is a `.mat` file. Ordinary ones are a list of settings: color, roughness, metal, glow and up to four pictures. Edit them in the **Material** panel.

When that is not enough, a material can be made of nodes.

![Six materials made of nodes](images/nodes.jpg)

## Nodes

1. Open a material, or select an object that has one.
2. Press **Nodes** in the Material panel, then **Make it of nodes**. It looks the same as before, but everything it does is now a node.
3. Add nodes, and connect them until the **Surface** node gets what you want.

| To | Do |
|----|----|
| add a node | right click or Space, type a few letters, Enter |
| connect | drag from a dot to another dot |
| add what comes next | drag from a dot into the open |
| take a wire away | drag it off the input |
| change a number | drag it, with Shift for small steps, or use the list on the right |
| pick several | drag a box, or click with Shift |
| copy, delete | Ctrl+D, Delete |
| move the view | middle button and wheel, F shows everything |
| undo, save | Ctrl+Z and Ctrl+S mean the material while its panel has the focus |

Every node shows what comes out of it. The Surface node shows the material on a ball.

With nothing picked, the list on the right has the settings of the whole material: **See-through**, **Two sides** and **Holes**. Both see-through surfaces and holes use **Alpha**.

## What there is

* **Input:** numbers, colors, coordinates, position on the object and in the world, normal, edge, distance, time, and a random number for each object.
* **Pictures:** up to four different ones in a material.
* **Coordinates:** tiling, scrolling, and projection from the side for things without good coordinates.
* **Patterns:** noise, cells, checker, bricks.
* **Color and math:** mix, ramp, smooth step and the usual operations.
* **Surface:** height to normal, for bumps from any pattern.

## What it costs

The line above the nodes says how many steps a pixel takes, and their weight. Noise counts 8 for each layer of detail, cells count 30, everything else 1. Whatever is never used, always the same, or there twice costs nothing extra. The Optimizer warns above a weight of 120.

Measured on a Radeon RX 6600 at 1920x1080 with the material on the whole screen, time for lighting:

| Material | Time |
|----------|------|
| Ordinary | 0.43 ms |
| Tiles with one picture | 0.46 ms |
| Bricks with noise and bumps | 1.03 ms |
| Lava | 1.04 ms |
| Rust | 1.28 ms |

A game needs no shader compiler. Each graph gets a shader of its own, put together in the background from parts that come with the engine. Until it is ready, usually for a moment, a slower shader that can run any graph draws the same picture. Materials that differ only in numbers and pictures share a shader.

## Limits

* Objects with node materials are lit by everything and cast shadows like all others, but light that bounces off them has their average color.
* Nodes change how a surface looks, not where it is.
* Grass does not grow on them.
