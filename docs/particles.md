# Particles

Add a **Particle emitter** to an entity. Particles fly out around its up axis, in a cone of **Spread** degrees.

They have no state. Every tick an emitter notes how many were born, where, and with which settings. From that and the time that has passed, the GPU works out where each one is now. This is why

* the CPU does the same work for ten and for a million,
* they move smoothly at any frame rate, also between two ticks,
* an emitter that moves fast leaves an even trail,
* going back in time in the editor shows the same sparks again.

Speed, spread, lifetime, gravity and drag belong to the moment of birth: change them, and what is already in the air flies on as before. Colors and sizes change for all at once.

**Additive** is for fire, sparks and light. Without it a particle covers what is behind it, as smoke does, and all of them are sorted by distance on the GPU. One emitter can have 262,144 at a time, and a scene can show 1,048,576. Beyond that the emitters that were made last show fewer.

They do not collide with anything. For a few things that bounce, use rigid bodies.

Measured in 1920 x 1080 on a Core i9-10900K and a Radeon RX 6600, 12 emitters in an otherwise nearly empty scene, median of the whole frame:

| | 108,000, before | 108,000 | 1,044,000 |
| --- | --- | --- | --- |
| Sparks | 2.5 ms | 1.6 ms | 1.9 ms |
| Smoke, sorted | 9.9 ms | 1.9 ms | 4.8 ms |
| CPU per frame, smoke | 8.9 ms | 0.5 ms | 0.6 ms |

"Before" moved, sorted and uploaded every particle on the CPU. The particles were half as large in the last column.
