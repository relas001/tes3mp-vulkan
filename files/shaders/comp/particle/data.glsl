struct FrameArgs
{
    mat4 worldOffset;
    mat4 emitMatrix;
    ivec4 emitCount; // x: new particles in this frame, y: counts the ones that are done, z: seed of the random numbers
    vec4 time;
    // Particles that leave this box on one side come back in on the other side. The size is 0 without a box.
    vec4 boxCenter;
    vec4 boxSize;
};

struct EmitArgs
{
    vec4 offsetRandom;
    vec4 direction;
    vec4 velocityLifetime;
};

struct SizeArgs
{
    float growTime;
    float fadeTime;
    float defaultSize;
    float dummy;
};

struct GravityArgs
{
    vec4 positionDecay;
    vec4 directionForce;
};

struct CollideArgs
{
    vec4 positionBounce;
    vec4 xVectorRadius;
    vec4 yVectorRadius;
    vec4 plane;
};

struct SimulateArgs
{
    EmitArgs emit;
    SizeArgs size;
    GravityArgs gravity;
    CollideArgs collide;
};
