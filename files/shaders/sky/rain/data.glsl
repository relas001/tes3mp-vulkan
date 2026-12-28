// See MWRender::Rain
struct RainData
{
    // The size of the box around the camera. .w: alpha
    vec4 box;
    // Units per second. .w: the lifetime of a drop in seconds
    vec4 velocity;
    // The position of the camera modulo the size of the box. .w: number of drops
    vec4 camera;
    // Lifetimes since the rain has started: x = whole ones, y = the rest
    vec4 time;
};
