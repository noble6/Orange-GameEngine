// Grass that grows from the painted layers of a terrain. Shared by the pass that places it and the ones that draw it.
#define GRASS_LEVELS 3
#define GRASS_TILE 4.0      // Meters.
#define GRASS_BLOCKS 48     // Groups of 64 places in a tile.

struct Blade {
    vec3 root;
    uint size;     // Height and width as halves.
    uint lean;     // Direction and bend as halves.
    uint normal;   // Of the ground, x and z as halves.
    uint material;
    float tint;
};

struct GrassLayer {
    vec4 shape;    // height, density, width, material
};

layout(set = 0, binding = 18, std430) readonly buffer GrassPlan {
    vec4 map;      // World x and z of the first point, points per meter in x and z.
    vec4 form;     // Points per side, world height of zero, height scale, how far grass grows from the camera.
    vec4 wind;     // Direction, strength, time.
    vec4 benders[8];  // Characters that push grass aside. xyz and reach.
    GrassLayer layers[4];
    vec4 lakes[8];      // Two each: from the world into -1 to 1 along X and along Z. y of the first is the surface.
    uvec4 grassCounts;  // benders, jobs, lakes
    // Tile x and z, block, and the pieces of road in it: how many in the upper 8 bits, and the first of them. Behind the
    // jobs come the pieces: both ends from the corner of the tile as halves, half the width.
    uvec4 jobs[];
};
