// Matches GpuWater in SceneRenderer.cpp and the waves in Water.cpp.
#define WAVES 8
#define WATER_RINGS 144
#define WATER_SIDES 224

struct Water {
    vec4 rowX, rowZ;   // From the world into -1 to 1 across the area. rowZ.w and rowX.w: offsets
    vec4 color;        // What is left of white light after a stretch of it. w: that stretch in meters
    vec4 shape;        // height of the surface, choppiness, foam, ripples
    vec4 reach;        // radius of the grid, first ring, 1 if the camera is below, bumps texture
    vec4 more;         // caustics, noise texture, time, roughness
    vec4 waves[WAVES]; // direction times frequency, amplitude, phase
};
layout(set = 0, binding = 24, std430) readonly buffer Waters { Water waters[]; };
