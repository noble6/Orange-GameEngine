# Finding and fixing slow frames

## In the editor

**Optimizer** (Window menu) answers two questions about the open scene.

*What does each feature cost here?* **Measure this view** switches every render feature off and on again, one at a time, and compares GPU timers. Differences smaller than the measured noise are reported as "no difference". **Apply** keeps a change. **Fit the budget** applies the least visible savings first and stops as soon as the frame fits. **Save to project** stores the result in `project.json`, and exported games start with it.

*What is wasted?* **Check the scene** looks for broken references and wasted work. Most findings have a **Fix** button, and every fix can be undone.

| Finding | Meaning |
| --- | --- |
| `missing-file`, `missing-clip`, `no-camera` | The scene is broken |
| `no-detail-levels` | A dense mesh could not be simplified and is drawn in full at any distance |
| `tiny-shadows` | Small objects cast shadows nobody can see |
| `light-range` | A lamp reaches much further than its brightness |
| `shadow-views` | More shadowed lamps than the atlas can keep |
| `many-suns` | Only one directional light casts shadows |
| `same-material` | Several material files with identical contents |
| `mesh-collider`, `dynamic-mesh` | Collision geometry that is heavier than it needs to be |

**Profiler** shows GPU time per pass and CPU time per system. The debug views in the toolbar show overdraw, detail levels, shadow cascades and lights per cluster. **Render Settings** can freeze culling, so you can fly around and see what was skipped.

## On the command line

```bash
orange_player game --audit                        # exit code 1 if anything is broken
orange_player game --budget-ms=8 --offscreen      # exit code 3 if the 95th percentile GPU frame is over 8 ms
orange_player game --benchmark --offscreen        # pass by pass report
orange_player --stress=100000 --benchmark --offscreen
```

The first two are made for continuous integration.

## What the engine already does

* One indirect draw per mesh and detail level. The CPU cost of drawing does not depend on the number of objects.
* Two phase occlusion culling on the GPU, against the depth of the previous frame and then again for what became visible.
* A depth prepass with an equal test, so every pixel is shaded once.
* Detail levels are built on import and chosen by their error in pixels, not by distance.
* Light lists per cluster. Lamp shadows are cached and redrawn only when a light or a caster in range moves.
* Animation runs at 60 Hz near the camera and less often far away.
* Rays, characters and the search for touching pairs go through a tree of boxes. With 9,650 bodies and 150 walking characters a tick takes 3.5 ms, where looking at every body took 55.
* Physics uses all cores and still gives the same result on every run and on any number of cores. Groups of bodies that touch are solved side by side. One large heap is sorted by color, so that contacts of one color share no body, and is solved by up to eight threads. 4,000 bodies that fall into one heap and stay awake, 16,000 contacts, take 5.4 ms per tick instead of 17.5 on one core of a Core i9-10900K.
* Characters are posed and fitted to the ground on all cores too.
* Whatever comes, goes or changes is followed piece by piece, in physics and on the GPU. How much it costs to make or remove an object hardly depends on how many others there are.
* Static scenes upload nothing. Only moved objects are written.
* Pictures are block compressed on import, and only the detail in view is in GPU memory, see [assets](assets.md).
* Features a scene does not use are separate pipelines, so they cost nothing.
