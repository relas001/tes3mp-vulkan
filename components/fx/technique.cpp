#include "technique.hpp"

#include <algorithm>
#include <memory>
#include <type_traits>
#include <unordered_map>

#include "lexer.hpp"

// The parser of OpenMW, but the result is plain data instead of OSG objects

namespace fx
{
    std::pair<int, int> Size::get(int frameWidth, int frameHeight) const
    {
        int scaledWidth = frameWidth;
        int scaledHeight = frameHeight;

        if (widthRatio)
            scaledWidth = static_cast<int>(frameWidth * widthRatio.value());
        else if (width)
            scaledWidth = width.value();

        if (heightRatio && heightRatio.value() > 0.f)
            scaledHeight = static_cast<int>(frameHeight * heightRatio.value());
        else if (height)
            scaledHeight = height.value();

        return { scaledWidth, scaledHeight };
    }

    const Uniform* Technique::findUniform(std::string_view name) const
    {
        for (const auto& uniform : uniforms)
            if (uniform.name == name)
                return &uniform;
        return nullptr;
    }

    const RenderTarget* Technique::findRenderTarget(std::string_view name) const
    {
        for (const auto& target : renderTargets)
            if (target.name == name)
                return &target;
        return nullptr;
    }

    namespace
    {
        constexpr std::array<std::pair<std::string_view, FlagsType>, 6> sTechniqueFlags = { {
            { "disable_interiors", Flag_Disable_Interiors },
            { "disable_exteriors", Flag_Disable_Exteriors },
            { "disable_underwater", Flag_Disable_Underwater },
            { "disable_abovewater", Flag_Disable_Abovewater },
            { "disable_sunglare", Flag_Disable_SunGlare },
            { "hidden", Flag_Hidden },
        } };

        constexpr std::array<std::pair<std::string_view, SourceFormat>, 6> sSourceFormats = { {
            { "red", SourceFormat::Red },
            { "rg", SourceFormat::RG },
            { "rgb", SourceFormat::RGB },
            { "bgr", SourceFormat::BGR },
            { "rgba", SourceFormat::RGBA },
            { "bgra", SourceFormat::BGRA },
        } };

        constexpr std::array<std::pair<std::string_view, SourceType>, 10> sSourceTypes = { {
            { "byte", SourceType::Byte },
            { "unsigned_byte", SourceType::UnsignedByte },
            { "short", SourceType::Short },
            { "unsigned_short", SourceType::UnsignedShort },
            { "int", SourceType::Int },
            { "unsigned_int", SourceType::UnsignedInt },
            { "unsigned_int_24_8", SourceType::UnsignedInt24_8 },
            { "half_float", SourceType::HalfFloat },
            { "float", SourceType::Float },
            { "double", SourceType::Double },
        } };

        constexpr std::array<std::pair<std::string_view, Format>, 16> sInternalFormats = { {
            { "red", Format::Red },
            { "r16f", Format::R16F },
            { "r32f", Format::R32F },
            { "rg", Format::RG },
            { "rg16f", Format::RG16F },
            { "rg32f", Format::RG32F },
            { "rgb", Format::RGB },
            { "rgb16f", Format::RGB16F },
            { "rgb32f", Format::RGB32F },
            { "rgba", Format::RGBA },
            { "rgba16f", Format::RGBA16F },
            { "rgba32f", Format::RGBA32F },
            { "depth_component16", Format::Depth16 },
            { "depth_component24", Format::Depth24 },
            { "depth_component32", Format::Depth32 },
            { "depth_component32f", Format::Depth32F },
        } };

        constexpr std::array<std::pair<std::string_view, Compression>, 13> sCompressions = { {
            { "auto", Compression::Auto },
            { "arb", Compression::Arb },
            { "s3tc_dxt1", Compression::S3tcDxt1 },
            { "s3tc_dxt3", Compression::S3tcDxt3 },
            { "s3tc_dxt5", Compression::S3tcDxt5 },
            { "pvrtc_2bpp", Compression::Pvrtc2bpp },
            { "pvrtc_4bpp", Compression::Pvrtc4bpp },
            { "etc", Compression::Etc },
            { "etc2", Compression::Etc2 },
            { "rgtc1", Compression::Rgtc1 },
            { "rgtc2", Compression::Rgtc2 },
            { "s3tc_dxt1c", Compression::S3tcDxt1c },
            { "s3tc_dxt1a", Compression::S3tcDxt1a },
        } };

        constexpr std::array<std::pair<std::string_view, Wrap>, 4> sWrapModes = { {
            { "clamp_to_edge", Wrap::ClampToEdge },
            { "clamp_to_border", Wrap::ClampToBorder },
            { "repeat", Wrap::Repeat },
            { "mirror", Wrap::Mirror },
        } };

        constexpr std::array<std::pair<std::string_view, Filter>, 6> sFilterModes = { {
            { "linear", Filter::Linear },
            { "linear_mipmap_linear", Filter::LinearMipmapLinear },
            { "linear_mipmap_nearest", Filter::LinearMipmapNearest },
            { "nearest", Filter::Nearest },
            { "nearest_mipmap_linear", Filter::NearestMipmapLinear },
            { "nearest_mipmap_nearest", Filter::NearestMipmapNearest },
        } };

        constexpr std::array<std::pair<std::string_view, BlendFactor>, 15> sBlendFactors = { {
            { "dst_alpha", BlendFactor::DstAlpha },
            { "dst_color", BlendFactor::DstColor },
            { "one", BlendFactor::One },
            { "one_minus_dst_alpha", BlendFactor::OneMinusDstAlpha },
            { "one_minus_dst_color", BlendFactor::OneMinusDstColor },
            { "one_minus_src_alpha", BlendFactor::OneMinusSrcAlpha },
            { "one_minus_src_color", BlendFactor::OneMinusSrcColor },
            { "src_alpha", BlendFactor::SrcAlpha },
            { "src_alpha_saturate", BlendFactor::SrcAlphaSaturate },
            { "src_color", BlendFactor::SrcColor },
            { "constant_color", BlendFactor::ConstantColor },
            { "one_minus_constant_color", BlendFactor::OneMinusConstantColor },
            { "constant_alpha", BlendFactor::ConstantAlpha },
            { "one_minus_constant_alpha", BlendFactor::OneMinusConstantAlpha },
            { "zero", BlendFactor::Zero },
        } };

        constexpr std::array<std::pair<std::string_view, BlendOp>, 8> sBlendOps = { {
            { "rgba_min", BlendOp::RgbaMin },
            { "rgba_max", BlendOp::RgbaMax },
            { "alpha_min", BlendOp::AlphaMin },
            { "alpha_max", BlendOp::AlphaMax },
            { "logic_op", BlendOp::LogicOp },
            { "add", BlendOp::Add },
            { "subtract", BlendOp::Subtract },
            { "reverse_subtract", BlendOp::ReverseSubtract },
        } };

        bool ciEqual(std::string_view a, std::string_view b)
        {
            return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
                const auto lower = [](char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c; };
                return lower(x) == lower(y);
            });
        }

        std::string quoted(std::string_view s)
        {
            return "'" + std::string(s) + "'";
        }

        // The blocks of a pass can be in any order
        struct PassDraft
        {
            Pass pass;
            bool hasVertex = false;
            bool hasFragment = false;
            bool hasCompute = false;
        };

        class Parser
        {
        public:
            Parser(std::string name, std::string_view source)
                : mBuffer(source)
            {
                mTechnique.name = std::move(name);
                std::string normalized;
                normalized.reserve(mBuffer.size());
                for (std::size_t i = 0; i < mBuffer.size(); ++i)
                {
                    if (mBuffer[i] == '\r' && i + 1 < mBuffer.size() && mBuffer[i + 1] == '\n')
                        continue;
                    normalized.push_back(mBuffer[i]);
                }
                mBuffer = std::move(normalized);
                mLexer = std::make_unique<Lexer::Lexer>(mBuffer);
            }

            Technique run()
            {
                parse();

                if (mPassKeys.empty())
                    error("no pass list found, ensure you define one in a 'technique' block");

                for (const auto& name : mPassKeys)
                {
                    auto it = mPassMap.find(name);
                    if (it == mPassMap.end())
                        error("pass " + quoted(name)
                            + " was found in the pass list, but there was no matching 'fragment', 'vertex' or "
                              "'compute' block");

                    const PassDraft& draft = it->second;
                    if (draft.pass.type == Pass::Type::Pixel && !draft.hasFragment)
                        error("pass " + quoted(name) + " has no 'fragment' block");

                    if (!draft.pass.target.empty() && !mTechnique.findRenderTarget(draft.pass.target))
                        error("target " + quoted(draft.pass.target) + " not defined");

                    mTechnique.passes.push_back(draft.pass);
                }

                if (mTechnique.passes.empty())
                    error("invalid pass list, no passes defined for technique");

                return std::move(mTechnique);
            }

        private:
            [[noreturn]] void error(const std::string& msg) { mLexer->error(msg); }

            template <class T>
            void expect(const std::string& err = "")
            {
                mToken = mLexer->next();
                if (!std::holds_alternative<T>(mToken))
                {
                    if (err.empty())
                        error("Expected " + std::string(T::repr));
                    else
                        error(err + ". Expected " + std::string(T::repr));
                }
            }

            template <class T>
            bool isNext()
            {
                return std::holds_alternative<T>(mLexer->peek());
            }

            std::string_view asLiteral() const { return std::get<Lexer::Literal>(mToken).value; }

            void parse()
            {
                for (auto t = mLexer->next(); !std::holds_alternative<Lexer::Eof>(t); t = mLexer->next())
                {
                    std::visit(
                        [this](auto&& arg) {
                            using T = std::decay_t<decltype(arg)>;

                            if constexpr (std::is_same_v<Lexer::Shared, T>)
                                parseBlock<Lexer::Shared>(false);
                            else if constexpr (std::is_same_v<Lexer::Technique, T>)
                                parseBlock<Lexer::Technique>(false);
                            else if constexpr (std::is_same_v<Lexer::Render_Target, T>)
                                parseBlock<Lexer::Render_Target>();
                            else if constexpr (std::is_same_v<Lexer::Vertex, T>)
                                parseBlock<Lexer::Vertex>();
                            else if constexpr (std::is_same_v<Lexer::Fragment, T>)
                                parseBlock<Lexer::Fragment>();
                            else if constexpr (std::is_same_v<Lexer::Compute, T>)
                                parseBlock<Lexer::Compute>();
                            else if constexpr (std::is_same_v<Lexer::Sampler_1D, T>)
                                parseBlock<Lexer::Sampler_1D>();
                            else if constexpr (std::is_same_v<Lexer::Sampler_2D, T>)
                                parseBlock<Lexer::Sampler_2D>();
                            else if constexpr (std::is_same_v<Lexer::Sampler_3D, T>)
                                parseBlock<Lexer::Sampler_3D>();
                            else if constexpr (std::is_same_v<Lexer::Uniform_Bool, T>)
                                parseBlock<Lexer::Uniform_Bool>();
                            else if constexpr (std::is_same_v<Lexer::Uniform_Float, T>)
                                parseBlock<Lexer::Uniform_Float>();
                            else if constexpr (std::is_same_v<Lexer::Uniform_Int, T>)
                                parseBlock<Lexer::Uniform_Int>();
                            else if constexpr (std::is_same_v<Lexer::Uniform_Vec2, T>)
                                parseBlock<Lexer::Uniform_Vec2>();
                            else if constexpr (std::is_same_v<Lexer::Uniform_Vec3, T>)
                                parseBlock<Lexer::Uniform_Vec3>();
                            else if constexpr (std::is_same_v<Lexer::Uniform_Vec4, T>)
                                parseBlock<Lexer::Uniform_Vec4>();
                            else
                                error("invalid top level block");
                        },
                        t);
                }
            }

            template <class T>
            void parseBlock(bool named = true)
            {
                mBlockName = T::repr;

                if (named)
                {
                    expect<Lexer::Literal>("name is required for preceeding block declaration");

                    mBlockName = std::get<Lexer::Literal>(mToken).value;

                    if (isNext<Lexer::Open_Parenthesis>())
                        parseBlockHeader();
                }

                expect<Lexer::Open_bracket>();

                parseBlockImp<T>();

                expect<Lexer::Close_bracket>();
            }

            template <class T>
            void parseBlockImp()
            {
                if constexpr (std::is_same_v<Lexer::Shared, T>)
                    parseShared();
                else if constexpr (std::is_same_v<Lexer::Technique, T>)
                    parseTechniqueBlock();
                else if constexpr (std::is_same_v<Lexer::Render_Target, T>)
                    parseRenderTarget();
                else if constexpr (std::is_same_v<Lexer::Vertex, T> || std::is_same_v<Lexer::Fragment, T>
                    || std::is_same_v<Lexer::Compute, T>)
                    parseShader<T>();
                else if constexpr (std::is_same_v<Lexer::Sampler_1D, T>)
                    parseSampler<T>(1);
                else if constexpr (std::is_same_v<Lexer::Sampler_2D, T>)
                    parseSampler<T>(2);
                else if constexpr (std::is_same_v<Lexer::Sampler_3D, T>)
                    parseSampler<T>(3);
                else if constexpr (std::is_same_v<Lexer::Uniform_Bool, T>)
                    parseUniform<bool, bool>();
                else if constexpr (std::is_same_v<Lexer::Uniform_Float, T>)
                    parseUniform<float, float>();
                else if constexpr (std::is_same_v<Lexer::Uniform_Int, T>)
                    parseUniform<int, int>();
                else if constexpr (std::is_same_v<Lexer::Uniform_Vec2, T>)
                    parseUniform<Vec2, Lexer::Vec2>();
                else if constexpr (std::is_same_v<Lexer::Uniform_Vec3, T>)
                    parseUniform<Vec3, Lexer::Vec3>();
                else if constexpr (std::is_same_v<Lexer::Uniform_Vec4, T>)
                    parseUniform<Vec4, Lexer::Vec4>();
            }

            std::string getBlockWithLineDirective()
            {
                auto block = mLexer->getLastJumpBlock();
                return "\n#line " + std::to_string(block.line + 1) + "\n" + std::string(block.content) + "\n";
            }

            void parseShared()
            {
                if (!mLexer->jump())
                    error("unterminated 'shared' block, expected closing brackets");

                if (!mTechnique.shared.empty())
                    error("repeated 'shared' block, only one allowed per technique file");

                mTechnique.shared = getBlockWithLineDirective();
            }

            void parseTechniqueBlock()
            {
                if (!mPassKeys.empty())
                    error("exactly one 'technique' block can appear per file");

                while (!isNext<Lexer::Close_bracket>() && !isNext<Lexer::Eof>())
                {
                    expect<Lexer::Literal>();

                    auto key = asLiteral();

                    expect<Lexer::Equal>();

                    if (key == "passes")
                    {
                        mPassKeys.clear();
                        for (auto pass : parseLiteralList())
                            mPassKeys.emplace_back(pass);
                    }
                    else if (key == "version")
                        mTechnique.version = parseString();
                    else if (key == "description")
                        mTechnique.description = parseString();
                    else if (key == "author")
                        mTechnique.author = parseString();
                    else if (key == "glsl_version")
                        mTechnique.glslVersion = parseInteger();
                    else if (key == "flags")
                        mTechnique.flags = parseFlags();
                    else if (key == "hdr")
                        mTechnique.hdr = parseBool();
                    else if (key == "pass_normals")
                        mTechnique.normals = parseBool();
                    else if (key == "pass_lights")
                        mTechnique.lights = parseBool();
                    else if (key == "jitter")
                        mTechnique.jitter = parseBool();
                    else if (key == "glsl_profile")
                        mTechnique.glslProfile = parseString();
                    else if (key == "glsl_extensions")
                    {
                        for (auto ext : parseLiteralList())
                            mTechnique.glslExtensions.emplace(ext);
                    }
                    else if (key == "dynamic")
                        mTechnique.dynamic = parseBool();
                    else
                        error("unexpected key " + quoted(key));

                    expect<Lexer::SemiColon>();
                }

                if (mPassKeys.empty())
                    error("pass list in 'technique' block cannot be empty.");
            }

            void parseRenderTarget()
            {
                if (mTechnique.findRenderTarget(mBlockName))
                    error("redeclaration of render target " + quoted(mBlockName));

                RenderTarget rt;
                rt.name = mBlockName;

                while (!isNext<Lexer::Close_bracket>() && !isNext<Lexer::Eof>())
                {
                    expect<Lexer::Literal>();

                    auto key = asLiteral();

                    expect<Lexer::Equal>();

                    if (key == "min_filter")
                        rt.minFilter = parseFilterMode();
                    else if (key == "mag_filter")
                        rt.magFilter = parseFilterMode();
                    else if (key == "wrap_s")
                        rt.wrapS = parseWrapMode();
                    else if (key == "wrap_t")
                        rt.wrapT = parseWrapMode();
                    else if (key == "width_ratio")
                        rt.size.widthRatio = parseFloat();
                    else if (key == "height_ratio")
                        rt.size.heightRatio = parseFloat();
                    else if (key == "width")
                        rt.size.width = parseInteger();
                    else if (key == "height")
                        rt.size.height = parseInteger();
                    else if (key == "internal_format")
                        rt.format = parseInternalFormat();
                    else if (key == "source_type")
                        rt.sourceType = parseSourceType();
                    else if (key == "source_format")
                        rt.sourceFormat = parseSourceFormat();
                    else if (key == "mipmaps")
                        rt.mipmaps = parseBool();
                    else if (key == "clear_color")
                        rt.clearColor = parseVec<Vec4, Lexer::Vec4>();
                    else
                        error("unexpected key " + quoted(key));

                    expect<Lexer::SemiColon>();
                }

                mTechnique.renderTargets.push_back(std::move(rt));
            }

            PassDraft& passDraft()
            {
                auto& draft = mPassMap[std::string(mBlockName)];
                draft.pass.name = mBlockName;
                return draft;
            }

            template <class T>
            void parseShader()
            {
                if (!mLexer->jump())
                    error("unterminated " + quoted(T::repr) + " block, expected closing brackets");

                PassDraft& draft = passDraft();

                if constexpr (std::is_same_v<Lexer::Vertex, T>)
                {
                    if (draft.hasCompute)
                        error("'compute' block already defined. Usage is ambiguous.");
                    else if (!draft.hasVertex)
                        draft.pass.vertex = getBlockWithLineDirective();
                    else
                        error("duplicate vertex shader for block " + quoted(mBlockName));
                    draft.hasVertex = true;
                    draft.pass.type = Pass::Type::Pixel;
                }
                else if constexpr (std::is_same_v<Lexer::Fragment, T>)
                {
                    if (draft.hasCompute)
                        error("'compute' block already defined. Usage is ambiguous.");
                    else if (!draft.hasFragment)
                        draft.pass.fragment = getBlockWithLineDirective();
                    else
                        error("duplicate fragment shader for block " + quoted(mBlockName));
                    draft.hasFragment = true;
                    draft.pass.type = Pass::Type::Pixel;
                }
                else
                {
                    if (draft.hasFragment)
                        error("'fragment' block already defined. Usage is ambiguous.");
                    else if (draft.hasVertex)
                        error("'vertex' block already defined. Usage is ambiguous.");
                    else if (draft.hasCompute)
                        error("duplicate compute shader for block " + quoted(mBlockName));
                    draft.pass.compute = getBlockWithLineDirective();
                    draft.hasCompute = true;
                    draft.pass.type = Pass::Type::Compute;
                }
            }

            bool nameTaken(std::string_view name) const
            {
                if (mTechnique.findUniform(name))
                    return true;
                for (const auto& sampler : mTechnique.samplers)
                    if (sampler.name == name)
                        return true;
                return false;
            }

            template <class T>
            void parseSampler(int dimensions)
            {
                if (nameTaken(mBlockName))
                    error("redeclaration of uniform " + quoted(mBlockName));

                Sampler sampler;
                sampler.name = mBlockName;
                sampler.dimensions = dimensions;
                bool haveSource = false;

                const bool is1D = dimensions == 1;
                const bool is3D = dimensions == 3;

                while (!isNext<Lexer::Close_bracket>() && !isNext<Lexer::Eof>())
                {
                    expect<Lexer::Literal>();

                    auto key = asLiteral();

                    expect<Lexer::Equal>();

                    if (!is1D && key == "min_filter")
                        sampler.minFilter = parseFilterMode();
                    else if (!is1D && key == "mag_filter")
                        sampler.magFilter = parseFilterMode();
                    else if (key == "wrap_s")
                        sampler.wrapS = parseWrapMode();
                    else if (key == "wrap_t")
                        sampler.wrapT = parseWrapMode();
                    else if (is3D && key == "wrap_r")
                        sampler.wrapR = parseWrapMode();
                    else if (key == "compression")
                        sampler.compression = parseCompression();
                    else if (key == "source_type")
                        sampler.sourceType = parseSourceType();
                    else if (key == "source_format")
                        sampler.sourceFormat = parseSourceFormat();
                    else if (key == "internal_format")
                        sampler.internalFormat = parseInternalFormat();
                    else if (key == "source")
                    {
                        sampler.source = parseString();
                        haveSource = true;
                    }
                    else
                        error("unexpected key " + quoted(key));

                    expect<Lexer::SemiColon>();
                }
                if (!haveSource)
                    error(std::string(T::repr) + " " + quoted(mBlockName) + " requires a filename");

                mTechnique.samplers.push_back(std::move(sampler));
            }

            template <class SrcT, class T>
            SrcT getUniformValue()
            {
                if constexpr (std::is_same_v<SrcT, Vec2> || std::is_same_v<SrcT, Vec3> || std::is_same_v<SrcT, Vec4>)
                    return parseVec<SrcT, T>();
                else if constexpr (std::is_same_v<SrcT, float>)
                    return parseFloat();
                else if constexpr (std::is_same_v<SrcT, int>)
                    return parseInteger();
                else
                {
                    static_assert(std::is_same_v<SrcT, bool>, "Unsupported type");
                    return parseBool();
                }
            }

            template <class SrcT, class T>
            void parseUniform()
            {
                if (nameTaken(mBlockName))
                    error("redeclaration of uniform " + quoted(mBlockName));

                Uniform uniform;
                UniformValue<SrcT> data;

                while (!isNext<Lexer::Close_bracket>() && !isNext<Lexer::Eof>())
                {
                    expect<Lexer::Literal>();

                    auto key = asLiteral();

                    expect<Lexer::Equal>("error parsing config for uniform block");

                    if (key == "default")
                        data.defaultValue = getUniformValue<SrcT, T>();
                    else if (key == "size")
                    {
                        if constexpr (std::is_same_v<bool, SrcT>)
                            error("bool arrays currently unsupported");
                        else
                        {
                            int size = parseInteger();
                            if (size > 1)
                                data.arraySize = static_cast<std::size_t>(size);
                        }
                    }
                    else if (key == "min")
                        data.min = getUniformValue<SrcT, T>();
                    else if (key == "max")
                        data.max = getUniformValue<SrcT, T>();
                    else if (key == "step")
                        uniform.step = parseFloat();
                    else if (key == "static")
                        uniform.isStatic = parseBool();
                    else if (key == "description")
                        uniform.description = parseString();
                    else if (key == "header")
                        uniform.header = parseString();
                    else if (key == "display_name")
                        uniform.displayName = parseString();
                    else if (key == "widget_type")
                        parseWidgetType<SrcT, T>(data);
                    else
                        error("unexpected key " + quoted(key));

                    expect<Lexer::SemiColon>();
                }

                if (data.arraySize > 0)
                    uniform.isStatic = false;

                uniform.name = mBlockName;
                uniform.value = std::move(data);

                mTechnique.uniforms.push_back(std::move(uniform));
            }

            template <class SrcT, class T>
            void parseWidgetType(UniformValue<SrcT>& data)
            {
                expect<Lexer::Literal>();

                if (asLiteral() != "choice")
                    error("unrecognized widget type " + quoted(asLiteral()));

                // widget_type = choice("Option A" = <T>, "Option B" = <T>);
                expect<Lexer::Open_Parenthesis>();

                std::vector<std::pair<std::string, SrcT>> choices;

                while (!isNext<Lexer::Eof>())
                {
                    std::string label(parseString());
                    expect<Lexer::Equal>();
                    SrcT value = getUniformValue<SrcT, T>();
                    choices.emplace_back(std::move(label), value);

                    if (isNext<Lexer::Comma>())
                    {
                        mToken = mLexer->next();

                        // A trailing comma is allowed
                        if (isNext<Lexer::Close_Parenthesis>())
                            break;

                        continue;
                    }

                    break;
                }

                data.choices = std::move(choices);

                expect<Lexer::Close_Parenthesis>();
            }

            std::vector<std::string_view> parseLiteralList()
            {
                std::vector<std::string_view> data;

                while (!isNext<Lexer::Eof>())
                {
                    expect<Lexer::Literal>();

                    data.emplace_back(std::get<Lexer::Literal>(mToken).value);

                    if (!isNext<Lexer::Comma>())
                        break;

                    mLexer->next();
                }

                return data;
            }

            void parseBlockHeader()
            {
                expect<Lexer::Open_Parenthesis>();

                if (isNext<Lexer::Close_Parenthesis>())
                {
                    mLexer->next();
                    return;
                }

                PassDraft& draft = passDraft();

                while (!isNext<Lexer::Eof>())
                {
                    expect<Lexer::Literal>("invalid key in block header");

                    std::string_view key = std::get<Lexer::Literal>(mToken).value;

                    expect<Lexer::Equal>();

                    if (key == "target")
                    {
                        expect<Lexer::Literal>();
                        draft.pass.target = asLiteral();
                    }
                    else if (key == "rt1")
                    {
                        expect<Lexer::Literal>();
                        draft.pass.renderTargets[0] = asLiteral();
                    }
                    else if (key == "rt2")
                    {
                        expect<Lexer::Literal>();
                        draft.pass.renderTargets[1] = asLiteral();
                    }
                    else if (key == "rt3")
                    {
                        expect<Lexer::Literal>();
                        draft.pass.renderTargets[2] = asLiteral();
                    }
                    else if (key == "blend")
                    {
                        expect<Lexer::Open_Parenthesis>();
                        BlendOp blendOp = parseBlendEquation();
                        expect<Lexer::Comma>();
                        BlendFactor blendSrc = parseBlendFuncMode();
                        expect<Lexer::Comma>();
                        BlendFactor blendDest = parseBlendFuncMode();
                        expect<Lexer::Close_Parenthesis>();

                        draft.pass.blendSource = blendSrc;
                        draft.pass.blendDest = blendDest;
                        if (blendOp != BlendOp::Add)
                            draft.pass.blendOp = blendOp;
                    }
                    // Had no effect in OpenMW either
                    else if (key == "clear")
                        parseBool();
                    else if (key == "clear_color")
                        parseVec<Vec4, Lexer::Vec4>();
                    else
                        error("unrecognized key " + quoted(key) + " in block header");

                    mToken = mLexer->next();

                    if (std::holds_alternative<Lexer::Comma>(mToken))
                    {
                        if (std::holds_alternative<Lexer::Close_Parenthesis>(mLexer->peek()))
                            error("leading comma in " + quoted(mBlockName) + " is not allowed");
                        else
                            continue;
                    }

                    if (std::holds_alternative<Lexer::Close_Parenthesis>(mToken))
                        return;
                }

                error("malformed block header");
            }

            template <class E, std::size_t N>
            E parseEnum(const std::array<std::pair<std::string_view, E>, N>& table, std::string_view what)
            {
                expect<Lexer::Literal>();

                for (const auto& [identifier, value] : table)
                {
                    if (asLiteral() == identifier)
                        return value;
                }

                error("unrecognized " + std::string(what) + " " + quoted(asLiteral()));
            }

            FlagsType parseFlags()
            {
                FlagsType flags = 0;
                for (const auto& term : parseLiteralList())
                {
                    bool found = false;
                    for (const auto& [identifier, bit] : sTechniqueFlags)
                    {
                        if (ciEqual(term, identifier))
                        {
                            flags |= bit;
                            found = true;
                            break;
                        }
                    }
                    if (!found)
                        error("unrecognized flag " + quoted(term));
                }
                return flags;
            }

            Filter parseFilterMode() { return parseEnum(sFilterModes, "filter mode"); }

            Wrap parseWrapMode()
            {
                expect<Lexer::Literal>();

                for (const auto& [identifier, mode] : sWrapModes)
                {
                    if (asLiteral() == identifier)
                        return mode;
                }

                if (asLiteral() == "clamp")
                    error(
                        "unsupported wrap mode 'clamp'; 'clamp_to_edge' was likely intended, look for an updated "
                        "shader or contact author");

                error("unrecognized wrap mode " + quoted(asLiteral()));
            }

            Compression parseCompression() { return parseEnum(sCompressions, "compression"); }

            Format parseInternalFormat() { return parseEnum(sInternalFormats, "internal format"); }

            SourceType parseSourceType() { return parseEnum(sSourceTypes, "source type"); }

            SourceFormat parseSourceFormat() { return parseEnum(sSourceFormats, "source format"); }

            BlendOp parseBlendEquation() { return parseEnum(sBlendOps, "blend equation"); }

            BlendFactor parseBlendFuncMode() { return parseEnum(sBlendFactors, "blend function"); }

            bool parseBool()
            {
                mToken = mLexer->next();

                if (std::holds_alternative<Lexer::True>(mToken))
                    return true;
                if (std::holds_alternative<Lexer::False>(mToken))
                    return false;

                error("expected 'true' or 'false' as boolean value");
            }

            std::string_view parseString()
            {
                expect<Lexer::String>();

                return std::get<Lexer::String>(mToken).value;
            }

            float parseFloat()
            {
                mToken = mLexer->next();

                if (std::holds_alternative<Lexer::Float>(mToken))
                    return std::get<Lexer::Float>(mToken).value;
                if (std::holds_alternative<Lexer::Integer>(mToken))
                    return static_cast<float>(std::get<Lexer::Integer>(mToken).value);

                error("expected float value");
            }

            int parseInteger()
            {
                expect<Lexer::Integer>();

                return std::get<Lexer::Integer>(mToken).value;
            }

            template <class VecT, class T>
            VecT parseVec()
            {
                expect<T>();
                expect<Lexer::Open_Parenthesis>();

                VecT value;
                constexpr std::size_t n = std::tuple_size_v<VecT>;

                for (std::size_t i = 0; i < n; ++i)
                {
                    value[i] = parseFloat();

                    if (i < n - 1)
                        expect<Lexer::Comma>();
                }

                expect<Lexer::Close_Parenthesis>("check definition of the vector");

                return value;
            }

            std::string mBuffer;
            std::unique_ptr<Lexer::Lexer> mLexer;
            Lexer::Token mToken;
            std::string_view mBlockName;

            Technique mTechnique;
            std::unordered_map<std::string, PassDraft> mPassMap;
            std::vector<std::string> mPassKeys;
        };
    }

    Technique parseTechnique(std::string name, std::string_view source)
    {
        const std::string label = name;
        try
        {
            Parser parser(std::move(name), source);
            return parser.run();
        }
        catch (const Lexer::LexerException& e)
        {
            throw ParseError("Failed parsing technique '" + label + "' " + e.what());
        }
    }
}
