#include "shaderbuilder.hpp"

#include <algorithm>
#include <cstdio>
#include <map>
#include <memory>
#include <mutex>
#include <set>

#include <glslang/Public/ResourceLimits.h>
#include <glslang/Public/ShaderLang.h>
#include <glslang/SPIRV/GlslangToSpv.h>

namespace fx
{
    namespace
    {
        // Based on Pass::getPassHeader of OpenMW
        constexpr char sHeader[] = R"GLSL(#version @version
@extensions
struct _omw_data
{
    mat4 projectionMatrix;
    mat4 invProjectionMatrix;
    mat4 viewMatrix;
    mat4 prevViewMatrix;
    mat4 invViewMatrix;
    vec4 eyePos;
    vec4 eyeVec;
    vec4 fogColor;
    vec4 ambientColor;
    vec4 skyColor;
    vec4 sunColor;
    vec4 sunPos;
    vec4 sunVec;
    vec2 resolution;
    vec2 rcpResolution;
    float fogNear;
    float fogFar;
    float near;
    float far;
    float fov;
    float gameHour;
    float sunVis;
    float waterHeight;
    bool isWaterEnabled;
    float simulationTime;
    float deltaSimulationTime;
    int frameNumber;
    float windSpeed;
    float weatherTransition;
    int weatherID;
    int nextWeatherID;
    bool isUnderwater;
    bool isInterior;
    vec4 jitter; // xy = this frame, zw = last frame, in UV units
};

#define OMW_API_VERSION 5
#define OMW_REVERSE_Z 1
#define OMW_RADIAL_FOG @radialFog
#define OMW_EXPONENTIAL_FOG @exponentialFog
#define OMW_HDR @hdr
#define OMW_NORMALS @normals
#define OMW_USE_BINDINGS 1
#define OMW_MULTIVIEW 0
#define omw_In in
#define omw_Out out
#define omw_Position gl_Position
#define omw_Texture1D texture
#define omw_Texture2D texture
#define omw_Texture2DArray texture
#define omw_Texture3D texture
// Drivers for OpenGL also accept the names from before GLSL 1.30
#define texture1D texture
#define texture2D texture
#define texture3D texture
#define texture1DLod textureLod
#define texture2DLod textureLod
#define texture3DLod textureLod
#define texture2DProj textureProj
#define omw_Vertex _omw_Vertex
#define omw_FragColor _omw_FragColor

@fragBinding

uniform sampler2D omw_SamplerLastShader;
uniform sampler2D omw_SamplerLastPass;
uniform sampler2D omw_SamplerDepth;
uniform sampler2D omw_SamplerNormals;
uniform sampler2D omw_SamplerDistortion;
// Where the point was in the last frame, relative to its position now. In pixels and without the jitter. Only available
// while an effect with jitter is active, see omw_HasMotion.
uniform sampler2D omw_SamplerMotion;

layout(std140) uniform _data { _omw_data omw; };

// The shadow map of the sun, also available with "effect shadows" in the settings. Everything is lit without it.
uniform sampler2DArrayShadow omw_SamplerShadow;

struct _omw_shadow_data
{
    mat4 viewToCascade[4];
    vec4 widths; // size of the maps in units
    vec4 lightView; // xyz = direction to the light in view space, w = size of the light source
    vec4 info; // x = number of cascades, y = resolution
};

layout(std140) uniform _omw_shadow { _omw_shadow_data omw_Shadow; };

bool omw_HasSunShadow()
{
    return omw_Shadow.info.x > 0.5;
}

// Returns 0 in the shadow and 1 in the sun, takes a position in view space
float omw_GetSunShadow(vec3 viewPos)
{
    // The first map that contains the position. The bias of one texel is the same as for the world.
    int count = int(omw_Shadow.info.x + 0.5);
    for (int i = 0; i < count; ++i)
    {
        vec3 biased = viewPos + omw_Shadow.lightView.xyz * omw_Shadow.widths[i] / max(omw_Shadow.info.y, 1.0);
        vec3 coord = (omw_Shadow.viewToCascade[i] * vec4(biased, 1.0)).xyz;
        if (all(lessThan(abs(coord - 0.5), vec3(0.499))))
            // The depth in the map is rounded to 16 bits
            return texture(omw_SamplerShadow, vec4(coord.xy, float(i), coord.z + 0.5 / 65535.0));
    }
    return 1.0;
}

// The lights of the scene, the nearest ones first. View::CollectLights::createEffectData fills the buffer.
struct _omw_PointLight
{
    vec4 colorRadius;
    vec4 position; // in view space. The w of the first one has the number of lights.
};

layout(std430) readonly buffer _omw_lights { _omw_PointLight omw_PointLightData[]; };

int omw_GetPointLightCount()
{
    return clamp(int(omw_PointLightData[0].position.w), 0, min(omw_PointLightData.length(), @maxPointLights));
}

vec3 omw_GetPointLightWorldPos(int index)
{
    return (omw.invViewMatrix * vec4(omw_PointLightData[index].position.xyz, 1.0)).xyz;
}

vec3 omw_GetPointLightDiffuse(int index)
{
    return omw_PointLightData[index].colorRadius.rgb;
}

float omw_GetPointLightRadius(int index)
{
    return omw_PointLightData[index].colorRadius.w;
}

vec3 omw_GetPointLightAttenuation(int index)
{
    float radius = max(omw_GetPointLightRadius(index), 1e-4);
    return vec3(@lightAttenuation);
}

mat4 omw_ProjectionMatrix()
{
    return omw.projectionMatrix;
}

mat4 omw_InvProjectionMatrix()
{
    return omw.invProjectionMatrix;
}

float omw_GetDepth(vec2 uv)
{
    float depth = omw_Texture2D(omw_SamplerDepth, uv).r;
#if OMW_REVERSE_Z
    return 1.0 - depth;
#else
    return depth;
#endif
}

vec4 omw_GetDistortion(vec2 uv)
{
    return omw_Texture2D(omw_SamplerDistortion, uv);
}

vec4 omw_GetLastShader(vec2 uv)
{
    return omw_Texture2D(omw_SamplerLastShader, uv);
}

vec4 omw_GetLastPass(vec2 uv)
{
    return omw_Texture2D(omw_SamplerLastPass, uv);
}

vec3 omw_GetNormals(vec2 uv)
{
    return omw_Texture2D(omw_SamplerNormals, uv).rgb * 2.0 - 1.0;
}

vec3 omw_GetNormalsWorldSpace(vec2 uv)
{
    return (vec4(omw_GetNormals(uv), 0.0) * omw.viewMatrix).rgb;
}

// The image has no alpha channel, so it reads as 1. The placeholder has 0.
bool omw_HasMotion()
{
    return omw_Texture2D(omw_SamplerMotion, vec2(0.5, 0.5)).a > 0.5;
}

vec2 omw_GetMotion(vec2 uv)
{
    return omw_Texture2D(omw_SamplerMotion, uv).xy;
}

// Uses the raw depth, because the precision would be lost with 1 - depth
vec3 omw_GetWorldPosFromUV(vec2 uv)
{
#if (OMW_REVERSE_Z == 1)
    float flippedDepth = omw_Texture2D(omw_SamplerDepth, uv).r; // = 1 - omw_GetDepth(uv)
#else
    float flippedDepth = omw_GetDepth(uv) * 2.0 - 1.0;
#endif
    vec4 clip_space = vec4(uv * 2.0 - 1.0, flippedDepth, 1.0);
    vec4 world_space = omw.invViewMatrix * (omw.invProjectionMatrix * clip_space);
    return world_space.xyz / world_space.w;
}

float omw_GetLinearDepth(vec2 uv)
{
#if (OMW_REVERSE_Z == 1)
    // near * far / (far + (1 - raw) * (near - far)) = near * far / (near + raw * (far - near))
    float rawDepth = omw_Texture2D(omw_SamplerDepth, uv).r;
    float dist = omw.near * omw.far / (omw.near + rawDepth * (omw.far - omw.near));
#else
    float depth = omw_GetDepth(uv) * 2.0 - 1.0;
    float dist = 2.0 * omw.near * omw.far / (omw.far + omw.near - depth * (omw.far - omw.near));
#endif

    return dist;
}

float omw_EstimateFogCoverageFromUV(vec2 uv)
{
#if OMW_RADIAL_FOG
    vec3 uvPos = omw_GetWorldPosFromUV(uv);
    float dist = length(uvPos - omw.eyePos.xyz);
#else
    float dist = omw_GetLinearDepth(uv);
#endif
#if OMW_EXPONENTIAL_FOG
    float fogValue = 1.0 - exp(-2.0 * max(0.0, dist - omw.fogNear/2.0) / (omw.fogFar - omw.fogNear/2.0));
#else
    float fogValue = clamp((dist - omw.fogNear) / (omw.fogFar - omw.fogNear), 0.0, 1.0);
#endif

    return fogValue;
}

#if OMW_HDR
uniform sampler2D omw_EyeAdaptation;
#endif

float omw_GetEyeAdaptation()
{
#if OMW_HDR
    return omw_Texture2D(omw_EyeAdaptation, vec2(0.5, 0.5)).r;
#else
    return 1.0;
#endif
}
)GLSL";

        constexpr char sDefaultVertex[] = R"GLSL(
#if OMW_USE_BINDINGS
    omw_In vec2 omw_Vertex;
#endif
omw_Out vec2 omw_TexCoord;

void main()
{
    omw_Position = vec4(omw_Vertex.xy, 0.0, 1.0);
    omw_TexCoord = omw_Position.xy * 0.5 + 0.5;
})GLSL";

        void replaceAll(std::string& text, std::string_view what, std::string_view with)
        {
            for (std::size_t pos = text.find(what); pos != std::string::npos; pos = text.find(what, pos + with.size()))
                text.replace(pos, what.size(), with);
        }

        // Static settings become constants
        std::string uniformGLSL(const Uniform& uniform)
        {
            return std::visit(
                [&](auto&& data) -> std::string {
                    using T = typename std::decay_t<decltype(data)>::value_type;
                    const bool isArray = data.arraySize > 0;
                    const bool useUniform = isArray || !uniform.isStatic;
                    const std::string uname
                        = isArray ? uniform.name + "[" + std::to_string(data.arraySize) + "]" : uniform.name;
                    const auto& v = data.defaultValue;
                    char buf[256];

                    if constexpr (std::is_same_v<T, Vec2>)
                    {
                        if (useUniform)
                            return "uniform vec2 " + uname + ";";
                        std::snprintf(buf, sizeof(buf), "const vec2 %s=vec2(%f,%f);", uniform.name.c_str(), v[0], v[1]);
                    }
                    else if constexpr (std::is_same_v<T, Vec3>)
                    {
                        if (useUniform)
                            return "uniform vec3 " + uname + ";";
                        std::snprintf(buf, sizeof(buf), "const vec3 %s=vec3(%f,%f,%f);", uniform.name.c_str(), v[0],
                            v[1], v[2]);
                    }
                    else if constexpr (std::is_same_v<T, Vec4>)
                    {
                        if (useUniform)
                            return "uniform vec4 " + uname + ";";
                        std::snprintf(buf, sizeof(buf), "const vec4 %s=vec4(%f,%f,%f,%f);", uniform.name.c_str(),
                            v[0], v[1], v[2], v[3]);
                    }
                    else if constexpr (std::is_same_v<T, float>)
                    {
                        if (useUniform)
                            return "uniform float " + uname + ";";
                        std::snprintf(buf, sizeof(buf), "const float %s=%f;", uniform.name.c_str(), v);
                    }
                    else if constexpr (std::is_same_v<T, int>)
                    {
                        if (useUniform)
                            return "uniform int " + uname + ";";
                        std::snprintf(buf, sizeof(buf), "const int %s=%d;", uniform.name.c_str(), v);
                    }
                    else
                    {
                        static_assert(std::is_same_v<T, bool>, "Non-exhaustive visitor");
                        if (useUniform)
                            return "uniform bool " + uname + ";";
                        std::snprintf(
                            buf, sizeof(buf), "const bool %s=%s;", uniform.name.c_str(), v ? "true" : "false");
                    }
                    return buf;
                },
                uniform.value);
        }

        // The same formula as in lib/light/equations.glsl
        std::string lightAttenuationGLSL(const LightAttenuation& a)
        {
            auto term = [](bool use, int method, float value, float radiusMult) -> std::string {
                if (!use)
                    return "0.0";
                char buf[128];
                if (method == 1)
                    std::snprintf(buf, sizeof(buf), "%f / (radius * %f)", value, radiusMult);
                else if (method == 2)
                    std::snprintf(buf, sizeof(buf), "%f / ((radius * %f) * (radius * %f))", value, radiusMult,
                        radiusMult);
                else
                    std::snprintf(buf, sizeof(buf), "%f", value);
                return buf;
            };
            char constant[64];
            std::snprintf(constant, sizeof(constant), "%f", a.useConstant ? a.constantValue : 0.f);
            return std::string(constant) + ", " + term(a.useLinear, a.linearMethod, a.linearValue, a.linearRadiusMult)
                + ", " + term(a.useQuadratic, a.quadraticMethod, a.quadraticValue, a.quadraticRadiusMult);
        }

        std::string passHeader(const Technique& technique, const Pass& pass, const BuildOptions& options, bool fragOut)
        {
            std::string header = sHeader;

            std::string extensions;
            for (const auto& extension : technique.glslExtensions)
                extensions += "#ifdef " + extension + "\n\t#extension " + extension + ": enable\n#endif\n";

            // Not simply 450, because newer versions have keywords like "patch" that some effects use as names
            const int version = std::max(330, technique.glslVersion);
            // for the buffer with the lights
            if (version < 430)
                extensions += "#extension GL_ARB_shader_storage_buffer_object : enable\n";
            if (version < 420)
            {
                extensions += "#extension GL_ARB_shader_image_load_store : enable\n";
                extensions += "#extension GL_ARB_shading_language_420pack : enable\n"; // int a[2] = { 1, 2 };
            }
            replaceAll(header, "@version", std::to_string(version));
            replaceAll(header, "@extensions", extensions);
            replaceAll(header, "@lightAttenuation", lightAttenuationGLSL(options.lightAttenuation));
            replaceAll(header, "@maxPointLights", std::to_string(options.maxPointLights));
            replaceAll(header, "@radialFog", options.radialFog ? "1" : "0");
            replaceAll(header, "@exponentialFog", options.exponentialFog ? "1" : "0");
            replaceAll(header, "@hdr", technique.hdr ? "1" : "0");
            replaceAll(header, "@normals", technique.normals ? "1" : "0");
            // OpenMW also declares it in the vertex shader, which would shift the numbers of the outputs here
            replaceAll(header, "@fragBinding", fragOut ? "out vec4 omw_FragColor;" : "");

            for (const auto& target : pass.renderTargets)
                if (!target.empty())
                    header += "uniform sampler2D " + target + ";";

            for (const auto& uniform : technique.uniforms)
                header += uniformGLSL(uniform);
            for (const auto& sampler : technique.samplers)
                header += "uniform sampler" + std::to_string(sampler.dimensions) + "D " + sampler.name + ";";

            header += technique.shared;
            return header;
        }

        void initGlslang()
        {
            static std::once_flag flag;
            std::call_once(flag, [] { glslang::InitializeProcess(); });
        }

        constexpr int sGlSampler1D = 0x8B5D;
        constexpr int sGlSampler2D = 0x8B5E;
        constexpr int sGlSampler3D = 0x8B5F;
        constexpr int sGlSampler2DArrayShadow = 0x8DC4;

        // Code that can never run, for example because of a setting that is a constant, is still in the SPIR-V. The images
        // and blocks that only this code uses are missing in the reflection, and all of them have the binding 0. Vulkan
        // wants them to fit the descriptor layout too, so they get a binding of their own.
        void bindDeadResources(std::vector<uint32_t>& code, std::vector<ResourceBinding>& resources)
        {
            enum Op
            {
                OpName = 5,
                OpTypeImage = 25,
                OpTypeSampledImage = 27,
                OpTypePointer = 32,
                OpFunctionCall = 57,
                OpVariable = 59,
                OpLoad = 61,
                OpAccessChain = 65,
                OpDecorate = 71
            };
            constexpr uint32_t sDecorationBinding = 33;
            constexpr uint32_t sUniformConstant = 0, sUniform = 2, sStorageBuffer = 12; // storage classes

            struct Variable
            {
                uint32_t id, type, storage;
            };
            std::vector<Variable> variables;
            std::map<uint32_t, std::string> names;
            std::map<uint32_t, uint32_t> parents; // from a pointer to its target, from a sampled image to the image
            std::map<uint32_t, uint32_t> imageDimensions;
            std::map<uint32_t, size_t> bindings; // where the number is in the code
            std::set<uint32_t> used;
            for (size_t i = 5; i < code.size() && (code[i] >> 16) != 0; i += code[i] >> 16)
            {
                const uint32_t* args = &code[i] + 1;
                switch (code[i] & 0xffff)
                {
                    case OpName:
                        names[args[0]] = reinterpret_cast<const char*>(args + 1);
                        break;
                    case OpTypeImage:
                        imageDimensions[args[0]] = args[2] + 1; // Dim1D is 0
                        break;
                    case OpTypeSampledImage:
                        parents[args[0]] = args[1];
                        break;
                    case OpTypePointer:
                        parents[args[0]] = args[2];
                        break;
                    case OpVariable:
                        if (args[2] == sUniformConstant || args[2] == sUniform || args[2] == sStorageBuffer)
                            variables.push_back({ args[1], args[0], args[2] });
                        break;
                    case OpDecorate:
                        if (args[1] == sDecorationBinding)
                            bindings[args[0]] = i + 3;
                        break;
                    case OpLoad:
                    case OpAccessChain:
                        used.insert(args[2]);
                        break;
                    case OpFunctionCall:
                        used.insert(args + 3, args + (code[i] >> 16) - 1);
                        break;
                }
            }

            for (const Variable& variable : variables)
            {
                const auto binding = bindings.find(variable.id);
                if (binding == bindings.end() || used.count(variable.id) == 0)
                    continue;
                const uint32_t type = parents[variable.type];
                const std::string& name = names[variable.storage == sUniformConstant ? variable.id : type];
                auto resource = std::find_if(
                    resources.begin(), resources.end(), [&](const ResourceBinding& other) { return other.name == name; });
                if (resource == resources.end())
                {
                    ResourceBinding dead;
                    dead.name = name;
                    dead.dead = true;
                    for (const ResourceBinding& other : resources)
                        dead.binding = std::max(dead.binding, other.binding + 1);
                    if (variable.storage == sUniformConstant)
                        dead.dimensions = static_cast<int>(imageDimensions[parents[type]]);
                    else
                        dead.kind = variable.storage == sUniform ? ResourceBinding::Kind::UniformBlock
                                                                 : ResourceBinding::Kind::StorageBlock;
                    resource = resources.insert(resources.end(), dead);
                }
                code[binding->second] = resource->binding;
            }
        }

        // A variable without a value is usually zero in OpenGL, and some effects rely on that. In Vulkan it can be
        // anything, for example coloured dots all over the picture. So every variable gets a zero to begin with, and
        // so does the colour of a pass. Only arrays don't get one, that can make a pass several times slower.
        void zeroVariables(std::vector<uint32_t>& code, bool fragment)
        {
            enum Op
            {
                OpTypeVoid = 19,
                OpTypeArray = 28,
                OpTypeStruct = 30,
                OpTypePointer = 32,
                OpTypeFunction = 33,
                OpConstantNull = 46,
                OpVariable = 59
            };
            constexpr uint32_t sOutput = 3, sPrivate = 6, sFunction = 7; // storage classes
            auto needsZero = [&code, fragment](size_t i) {
                if (code[i] != ((4u << 16) | OpVariable))
                    return false;
                const uint32_t storage = code[i + 3];
                return storage == sPrivate || storage == sFunction || (storage == sOutput && fragment);
            };

            std::map<uint32_t, uint32_t> targets; // from a pointer type to the type it points to
            std::map<uint32_t, uint32_t> zeros; // from a type to its zero
            std::set<uint32_t> arrays; // and structs with arrays
            for (size_t i = 5; i < code.size() && (code[i] >> 16) != 0; i += code[i] >> 16)
            {
                const uint32_t size = code[i] >> 16, op = code[i] & 0xffff;
                if (op == OpTypePointer)
                    targets[code[i + 1]] = code[i + 3];
                else if (op == OpTypeArray
                    || (op == OpTypeStruct
                        && std::any_of(code.begin() + i + 2, code.begin() + i + size,
                            [&arrays](uint32_t member) { return arrays.count(member) != 0; })))
                    arrays.insert(code[i + 1]);
                else if (needsZero(i) && arrays.count(targets[code[i + 1]]) == 0)
                    zeros.emplace(targets[code[i + 1]], 0);
            }
            for (auto& [type, zero] : zeros)
                zero = code[3]++; // the first number that isn't used yet

            std::vector<uint32_t> result(code.begin(), code.begin() + 5);
            for (size_t i = 5; i < code.size() && (code[i] >> 16) != 0; i += code[i] >> 16)
            {
                const uint32_t size = code[i] >> 16, op = code[i] & 0xffff;
                result.insert(result.end(), code.begin() + i, code.begin() + i + size);
                if (needsZero(i))
                {
                    if (const auto zero = zeros.find(targets[code[i + 1]]); zero != zeros.end())
                    {
                        result[result.size() - size] += 1u << 16;
                        result.push_back(zero->second);
                    }
                }
                else if (op >= OpTypeVoid && op <= OpTypeFunction)
                    if (const auto zero = zeros.find(code[i + 1]); zero != zeros.end())
                        result.insert(result.end(), { (3u << 16) | OpConstantNull, zero->first, zero->second });
            }
            code = std::move(result);
        }
    }

    PassSource buildPassSource(const Technique& technique, const Pass& pass, const BuildOptions& options)
    {
        if (pass.type == Pass::Type::Compute)
            throw BuildError("compute pass '" + pass.name + "' is not supported");

        PassSource source;
        source.vertex = passHeader(technique, pass, options, false) + (pass.vertex.empty() ? sDefaultVertex : pass.vertex);
        source.fragment = passHeader(technique, pass, options, true) + pass.fragment;
        return source;
    }

    static CompiledPass compilePass(const PassSource& source, const std::string& name, const char* preamble)
    {
        initGlslang();

        const EShMessages messages = static_cast<EShMessages>(EShMsgSpvRules | EShMsgVulkanRules);
        const TBuiltInResource* resources = GetDefaultResources();

        auto setup = [&](glslang::TShader& shader, EShLanguage stage, const std::string& text, const char* label) {
            const char* strings[] = { text.c_str() };
            const int lengths[] = { static_cast<int>(text.size()) };
            const char* names[] = { label };
            shader.setStringsWithLengthsAndNames(strings, lengths, names, 1);
            shader.setPreamble(preamble);
            shader.setEnvInput(glslang::EShSourceGlsl, stage, glslang::EShClientVulkan, 100);
            shader.setEnvClient(glslang::EShClientVulkan, glslang::EShTargetVulkan_1_2);
            shader.setEnvTarget(glslang::EShTargetSpv, glslang::EShTargetSpv_1_5);
            shader.setEnvInputVulkanRulesRelaxed();
            shader.setAutoMapLocations(true);
            shader.setAutoMapBindings(true);
            shader.setGlobalUniformBlockName("_omw_globals");
            shader.setGlobalUniformSet(0);
            shader.setGlobalUniformBinding(0);
            if (!shader.parse(resources, 450, false, messages))
                throw BuildError(name + " (" + label + "): " + shader.getInfoLog());
        };

        glslang::TShader vertex(EShLangVertex);
        glslang::TShader fragment(EShLangFragment);
        setup(vertex, EShLangVertex, source.vertex, "vertex");
        setup(fragment, EShLangFragment, source.fragment, "fragment");

        CompiledPass result;
        result.log = std::string(vertex.getInfoLog()) + fragment.getInfoLog();

        glslang::TProgram program;
        program.addShader(&vertex);
        program.addShader(&fragment);
        if (!program.link(messages))
            throw BuildError(name + " (link): " + program.getInfoLog());

        // The mapper crashes without a resolver
        std::unique_ptr<glslang::TIoMapper> ioMapper(glslang::GetGlslIoMapper());
        std::unique_ptr<glslang::TIoMapResolver> resolver(program.getGlslIoResolver(EShLangVertex));
        if (!program.mapIO(resolver.get(), ioMapper.get()))
            throw BuildError(name + " (mapIO): " + program.getInfoLog());

        // Without SeparateBuffers the storage buffers are listed among the uniform blocks
        if (!program.buildReflection(
                EShReflectionDefault | EShReflectionAllBlockVariables | EShReflectionSeparateBuffers))
            throw BuildError(name + " (reflection): " + program.getInfoLog());

        // Resources that the shader doesn't use have no binding, they must not get into the descriptor layout
        for (int i = 0; i < program.getNumUniformBlocks(); ++i)
        {
            const auto& block = program.getUniformBlock(i);
            if (block.getBinding() < 0)
                continue;
            ResourceBinding resource;
            resource.kind = ResourceBinding::Kind::UniformBlock;
            resource.name = block.name;
            resource.binding = static_cast<uint32_t>(block.getBinding());
            resource.size = static_cast<uint32_t>(block.size);
            result.resources.push_back(resource);
        }

        for (int i = 0; i < program.getNumBufferBlocks(); ++i)
        {
            const auto& block = program.getBufferBlock(i);
            if (block.getBinding() < 0)
                continue; // not used by the shader
            ResourceBinding resource;
            resource.kind = ResourceBinding::Kind::StorageBlock;
            resource.name = block.name;
            resource.binding = static_cast<uint32_t>(block.getBinding());
            resource.size = static_cast<uint32_t>(std::max(block.size, 0));
            result.resources.push_back(resource);
        }

        for (int i = 0; i < program.getNumUniformVariables(); ++i)
        {
            const auto& uniform = program.getUniform(i);
            const int type = uniform.glDefineType;
            if (type == sGlSampler1D || type == sGlSampler2D || type == sGlSampler3D || type == sGlSampler2DArrayShadow)
            {
                if (uniform.getBinding() < 0)
                    continue; // not used by the shader
                ResourceBinding resource;
                resource.name = uniform.name;
                resource.binding = static_cast<uint32_t>(uniform.getBinding());
                resource.dimensions = type == sGlSampler1D ? 1 : (type == sGlSampler3D ? 3 : 2);
                result.resources.push_back(resource);
            }
            else if (uniform.index >= 0)
            {
                BlockField field;
                field.block = program.getUniformBlock(uniform.index).name;
                field.name = uniform.name;
                field.offset = static_cast<uint32_t>(uniform.offset);
                field.arraySize = static_cast<uint32_t>(std::max(uniform.size, 1));
                field.glType = type;
                result.fields.push_back(field);
            }
        }

        result.vertexLocation = -1;
        for (int i = 0; i < program.getNumPipeInputs(); ++i)
        {
            const auto& input = program.getPipeInput(i);
            if (input.name == "_omw_Vertex" && (input.stages & EShLangVertexMask))
                result.vertexLocation = input.layoutLocation();
        }

        glslang::SpvOptions spvOptions;
        spvOptions.generateDebugInfo = false;
        spvOptions.disableOptimizer = true;
        spv::SpvBuildLogger logger;
        glslang::GlslangToSpv(*program.getIntermediate(EShLangVertex), result.vertex, &logger, &spvOptions);
        glslang::GlslangToSpv(*program.getIntermediate(EShLangFragment), result.fragment, &logger, &spvOptions);
        result.log += logger.getAllMessages();
        bindDeadResources(result.vertex, result.resources);
        bindDeadResources(result.fragment, result.resources);
        zeroVariables(result.vertex, false);
        zeroVariables(result.fragment, true);

        return result;
    }

    CompiledPass compilePass(const PassSource& source, const std::string& name)
    {
        try
        {
            return compilePass(source, name, "");
        }
        catch (const BuildError& e)
        {
            // The OpenGL driver of NVIDIA also takes numbers as conditions, so there are effects that do it
            if (std::string_view(e.what()).find("boolean expression expected") == std::string_view::npos)
                throw;
            return compilePass(source, name,
                "#define if(condition) if (bool(condition))\n#define while(condition) while (bool(condition))\n");
        }
    }
}
