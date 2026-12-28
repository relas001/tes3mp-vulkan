#ifndef OPENMW_COMPONENTS_FX_TECHNIQUE_H
#define OPENMW_COMPONENTS_FX_TECHNIQUE_H

#include <array>
#include <cstdint>
#include <limits>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace fx
{
    // The content of an .omwfx file (post processing effects of OpenMW 0.48 and newer). MWRender::PostProcessor
    // creates the images and pipelines.

    using Vec2 = std::array<float, 2>;
    using Vec3 = std::array<float, 3>;
    using Vec4 = std::array<float, 4>;

    using FlagsType = uint32_t;
    constexpr FlagsType Flag_Disable_Interiors = (1 << 0);
    constexpr FlagsType Flag_Disable_Exteriors = (1 << 1);
    constexpr FlagsType Flag_Disable_Underwater = (1 << 2);
    constexpr FlagsType Flag_Disable_Abovewater = (1 << 3);
    constexpr FlagsType Flag_Disable_SunGlare = (1 << 4);
    constexpr FlagsType Flag_Hidden = (1 << 5);

    enum class Filter
    {
        Linear,
        LinearMipmapLinear,
        LinearMipmapNearest,
        Nearest,
        NearestMipmapLinear,
        NearestMipmapNearest
    };

    enum class Wrap
    {
        ClampToEdge,
        ClampToBorder,
        Repeat,
        Mirror
    };

    // internal_format
    enum class Format
    {
        Red,
        R16F,
        R32F,
        RG,
        RG16F,
        RG32F,
        RGB,
        RGB16F,
        RGB32F,
        RGBA,
        RGBA16F,
        RGBA32F,
        Depth16,
        Depth24,
        Depth32,
        Depth32F
    };

    // source_format
    enum class SourceFormat
    {
        Red,
        RG,
        RGB,
        BGR,
        RGBA,
        BGRA
    };

    // source_type
    enum class SourceType
    {
        Byte,
        UnsignedByte,
        Short,
        UnsignedShort,
        Int,
        UnsignedInt,
        UnsignedInt24_8,
        HalfFloat,
        Float,
        Double
    };

    enum class Compression
    {
        Auto,
        Arb,
        S3tcDxt1,
        S3tcDxt3,
        S3tcDxt5,
        Pvrtc2bpp,
        Pvrtc4bpp,
        Etc,
        Etc2,
        Rgtc1,
        Rgtc2,
        S3tcDxt1c,
        S3tcDxt1a
    };

    enum class BlendFactor
    {
        DstAlpha,
        DstColor,
        One,
        OneMinusDstAlpha,
        OneMinusDstColor,
        OneMinusSrcAlpha,
        OneMinusSrcColor,
        SrcAlpha,
        SrcAlphaSaturate,
        SrcColor,
        ConstantColor,
        OneMinusConstantColor,
        ConstantAlpha,
        OneMinusConstantAlpha,
        Zero
    };

    enum class BlendOp
    {
        RgbaMin,
        RgbaMax,
        AlphaMin,
        AlphaMax,
        LogicOp,
        Add,
        Subtract,
        ReverseSubtract
    };

    // Relative to the frame or in pixels
    struct Size
    {
        std::optional<float> widthRatio;
        std::optional<float> heightRatio;
        std::optional<int> width;
        std::optional<int> height;

        std::pair<int, int> get(int frameWidth, int frameHeight) const;
    };

    struct RenderTarget
    {
        std::string name;
        Size size;
        Format format = Format::RGB;
        SourceFormat sourceFormat = SourceFormat::RGB;
        SourceType sourceType = SourceType::UnsignedByte;
        // Only with mipmaps, otherwise the image has a single level
        Filter minFilter = Filter::LinearMipmapLinear;
        Filter magFilter = Filter::Linear;
        Wrap wrapS = Wrap::ClampToEdge;
        Wrap wrapT = Wrap::ClampToEdge;
        bool mipmaps = false;
        // Only used for a new image, it isn't cleared every frame
        Vec4 clearColor = { 0.f, 0.f, 0.f, 1.f };
    };

    // The source is a path in the VFS
    struct Sampler
    {
        std::string name;
        int dimensions = 2;
        std::string source;
        Filter minFilter = Filter::LinearMipmapLinear;
        Filter magFilter = Filter::Linear;
        Wrap wrapS = Wrap::ClampToEdge;
        Wrap wrapT = Wrap::ClampToEdge;
        Wrap wrapR = Wrap::ClampToEdge;
        std::optional<Compression> compression;
        std::optional<Format> internalFormat;
        std::optional<SourceType> sourceType;
        std::optional<SourceFormat> sourceFormat;
    };

    template <class T>
    struct Limits
    {
        static T lowest() { return std::numeric_limits<T>::lowest(); }
        static T max() { return std::numeric_limits<T>::max(); }
    };

    template <std::size_t N>
    struct Limits<std::array<float, N>>
    {
        static std::array<float, N> lowest()
        {
            std::array<float, N> v;
            v.fill(std::numeric_limits<float>::lowest());
            return v;
        }
        static std::array<float, N> max()
        {
            std::array<float, N> v;
            v.fill(std::numeric_limits<float>::max());
            return v;
        }
    };

    template <class T>
    struct UniformValue
    {
        using value_type = T;
        T defaultValue = {};
        T min = Limits<T>::lowest();
        T max = Limits<T>::max();
        // 0 = not an array
        std::size_t arraySize = 0;
        // widget_type = choice("Label" = value, ...)
        std::vector<std::pair<std::string, T>> choices;
    };

    struct Uniform
    {
        std::string name;
        std::string displayName;
        std::string header;
        std::string description;
        // Changing a static value needs a new shader
        bool isStatic = true;
        double step = 1.0;
        std::variant<UniformValue<bool>, UniformValue<int>, UniformValue<float>, UniformValue<Vec2>,
            UniformValue<Vec3>, UniformValue<Vec4>>
            value;
    };

    struct Pass
    {
        enum class Type
        {
            Pixel,
            Compute
        };

        std::string name;
        Type type = Type::Pixel;
        // The code starts with a #line directive. Without a vertex shader the default one is used.
        std::string vertex;
        std::string fragment;
        std::string compute;

        // Empty = the frame itself
        std::string target;
        // Render targets that the pass reads
        std::array<std::string, 3> renderTargets;

        std::optional<BlendFactor> blendSource;
        std::optional<BlendFactor> blendDest;
        std::optional<BlendOp> blendOp; // not set for add, which is the default
    };

    struct Technique
    {
        std::string name; // file name without the extension

        std::string author;
        std::string description;
        std::string version;

        int glslVersion = 0; // 0 = not set
        std::string glslProfile;
        std::set<std::string> glslExtensions;

        FlagsType flags = 0;
        bool hdr = false;
        bool normals = false; // pass_normals
        bool lights = false; // pass_lights
        bool dynamic = false;
        // Not in OpenMW. For temporal antialiasing, the projection moves by a part of a pixel every frame, see omw.jitter.
        bool jitter = false;

        std::string shared; // code that is added to each shader

        std::vector<Uniform> uniforms;
        std::vector<Sampler> samplers;
        std::vector<RenderTarget> renderTargets;
        std::vector<Pass> passes; // in the order of the list "passes"

        const Uniform* findUniform(std::string_view name) const;
        const RenderTarget* findRenderTarget(std::string_view name) const;
    };

    struct ParseError : std::runtime_error
    {
        using std::runtime_error::runtime_error;
    };

    // The name is the file name without the extension. Throws ParseError.
    Technique parseTechnique(std::string name, std::string_view source);
}

#endif
