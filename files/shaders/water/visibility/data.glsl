#include "tiles.glsl"

struct DrawIndirectCommand
{
    uint vertexCount;
    uint instanceCount;
    uint firstVertex;
    uint firstInstance;
};

// The same as WaterVisibility::Data
struct WaterVisibilityData
{
    // Not 0 if any water can be seen
    uint visible;
    uint unused[3];
    // The rectangles of the refraction and of the reflection, which is drawn upside down
    DrawIndirectCommand covers[2];
    // Not 0 for each tile with water
    uint water[waterTiles * waterTiles];
    // How many tiles around the visible water are needed
    uint reach;
    // Rectangles without water, one tile high: left, right and top
    uint rectangles[waterTiles * waterTiles / 2];
};
