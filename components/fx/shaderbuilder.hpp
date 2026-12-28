#ifndef OPENMW_COMPONENTS_FX_SHADERBUILDER_H
#define OPENMW_COMPONENTS_FX_SHADERBUILDER_H

#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

#include "technique.hpp"

namespace fx
{
    // Creates the GLSL code of an effect and compiles it with glslang. The header with the omw_ functions is the one of
    // OpenMW, so the same effects work here. Two things are different:
    // - glslang puts uniforms outside of blocks into the block _omw_globals and assigns all bindings and locations. They
    //   are read from the reflection.
    // - Images have v = 0 at the top and the projection matrix is the one of Vulkan. This fits together, because effects
    //   use the matrices to get from the screen to the world.

    // The fallback settings LightAttenuation_*, these are the values of Morrowind.ini
    struct LightAttenuation
    {
        bool useConstant = false;
        float constantValue = 0.f;
        bool useLinear = true;
        int linearMethod = 1;
        float linearValue = 3.f;
        float linearRadiusMult = 1.f;
        bool useQuadratic = false;
        int quadraticMethod = 2;
        float quadraticValue = 16.f;
        float quadraticRadiusMult = 1.f;
    };

    struct BuildOptions
    {
        bool radialFog = false;
        bool exponentialFog = false;
        bool normals = false; // the frame has an image with normals
        LightAttenuation lightAttenuation;
        uint32_t maxPointLights = 0; // size of the light buffer
    };

    struct PassSource
    {
        std::string vertex;
        std::string fragment;
    };

    // Throws BuildError for compute passes, they aren't supported
    PassSource buildPassSource(const Technique& technique, const Pass& pass, const BuildOptions& options);

    // In descriptor set 0
    struct ResourceBinding
    {
        enum class Kind
        {
            Sampler,
            UniformBlock,
            StorageBlock // the lights of the scene
        };

        Kind kind = Kind::Sampler;
        // Name of the image or block: _data, _omw_globals, _omw_shadow or _omw_lights
        std::string name;
        uint32_t binding = 0;
        int dimensions = 2; // only for images
        uint32_t size = 0; // only for blocks, in bytes
        uint32_t stages = 0; // VkShaderStageFlags
    };

    // A member of a uniform block with std140 layout
    struct BlockField
    {
        std::string block;
        std::string name; // for example omw.eyePos
        uint32_t offset = 0;
        uint32_t arraySize = 1;
        int glType = 0; // for example GL_FLOAT_VEC4
    };

    struct CompiledPass
    {
        std::vector<uint32_t> vertex;
        std::vector<uint32_t> fragment;
        std::vector<ResourceBinding> resources;
        std::vector<BlockField> fields;
        int vertexLocation = -1; // of the full screen triangle, -1 if the shader doesn't use it
        std::string log; // warnings
    };

    struct BuildError : std::runtime_error
    {
        using std::runtime_error::runtime_error;
    };

    // The name is only used for messages. Throws BuildError with the log of glslang.
    CompiledPass compilePass(const PassSource& source, const std::string& name);
}

#endif
