#ifndef VSGOPENMW_VSGADAPTERS_MYGUI_RENDER_H
#define VSGOPENMW_VSGADAPTERS_MYGUI_RENDER_H

#include <MyGUI_RenderManager.h>
#include <vsg/core/Value.h>
#include <vsg/core/ref_ptr.h>
#include <vsg/vk/CommandBuffer.h>

#include <components/vsgutil/compilecontext.hpp>
#include <components/vsgutil/composite.hpp>

namespace vsg
{
    class BufferInfo;
    class ImageInfo;
    class Context;
    class CompileTraversal;
    class PipelineLayout;
    class PushConstants;
    class Context;
    class BindGraphicsPipeline;
    class RenderPass;
}
namespace vsgUtil
{
    class SetViewportState;
}

namespace vsgAdapters::mygui
{
    class Texture;

    class Render : public MyGUI::RenderManager, public MyGUI::IRenderTarget, public vsgUtil::Composite<vsg::Node>
    {
        friend class Node;
        void compilePipelines(vsg::Context& ctx);
        void render(vsg::RecordTraversal&);
        void recordCommands(vsg::CommandBuffer& commands) const;

        struct DrawCommand
        {
            VkPipeline pipeline;
            VkDescriptorSet texture;
            VkBuffer vertices;
            VkDeviceSize offset;
            uint32_t count;

            bool operator==(const DrawCommand&) const = default;
        };
        std::vector<DrawCommand> mCommands; // of this frame

        // Most frames draw the same as the one before, so the commands are kept in a secondary command buffer
        struct Recording
        {
            vsg::ref_ptr<vsg::CommandBuffer> commands;
            uint64_t lastFrame = 0;
        };
        std::vector<Recording> mRecordings;
        size_t mRecording = 0; // the last one
        std::vector<DrawCommand> mRecordedCommands;
        bool mRecordingOutdated = true;
        vsg::ref_ptr<vsg::RenderPass> mRenderPass;

        vsg::ref_ptr<vsgUtil::SetViewportState> mSetViewport;
        MyGUI::IntSize mViewSize;
        MyGUI::IntSize mExtent; // of the window, without the scaling factor
        bool mUpdate = false;
        MyGUI::RenderTargetInfo mInfo;
        using MapTexture = std::map<std::string, std::unique_ptr<Texture>>;
        MapTexture mTextures;

        float mInvScalingFactor = 1.f;
        vsg::ref_ptr<const vsg::Options> mImageOptions;
        vsg::ref_ptr<const vsg::Options> mShaderOptions;
        vsg::ref_ptr<vsg::CompileTraversal> mCompileTraversal;
        vsg::CompileTraversal* mPendingCompile{};
        std::vector<vsg::ref_ptr<vsg::BufferInfo>> mNewDynamicBufferInfo;
        std::vector<vsg::ref_ptr<vsg::ImageInfo>> mNewDynamicImageInfo;
        vsg::ref_ptr<vsgUtil::CompileContext> mCompileContext;
        vsg::ref_ptr<vsg::PipelineLayout> mPipelineLayout;

        std::string mInjectShader;
        std::vector<std::string> mPipelineNames;
        std::vector<vsg::ref_ptr<vsg::BindGraphicsPipeline>> mPipelines;

    public:
        Render(MyGUI::IntSize size, vsg::ref_ptr<vsgUtil::CompileContext> compileContext,
            const vsg::Options* imageOoptions, const vsg::Options* shaderOptions, float scalingFactor);
        ~Render();

        void setScalingFactor(float factor);

        const MyGUI::IntSize& getViewSize() const override { return mViewSize; }
        MyGUI::VertexColourType getVertexFormat() const override { return MyGUI::VertexColourType::ColourABGR; }
        MyGUI::IVertexBuffer* createVertexBuffer() override;
        void destroyVertexBuffer(MyGUI::IVertexBuffer* buffer) override;
        MyGUI::ITexture* createTexture(const std::string& name) override;
        void destroyTexture(MyGUI::ITexture* _texture) override;
        MyGUI::ITexture* getTexture(const std::string& name) override;

        void update(float dt) { onFrameEvent(dt); }

        void begin() override {}
        void end() override {}
        void doRender(MyGUI::IVertexBuffer* buffer, MyGUI::ITexture* texture, size_t count) override;

        const MyGUI::RenderTargetInfo& getInfo() const override { return mInfo; }

        void setViewSize(int width, int height) override;

        // The viewport has the size of the framebuffer, which is resized later than the window
        void setFramebufferExtent(uint32_t width, uint32_t height);

        // For layers that need another blend mode. Like setInjectState of the OSG version.
        void setInjectShader(const std::string& shaderName) { mInjectShader = shaderName; }

        void registerShader(const std::string& _shaderName, const std::string& _vertexProgramFile,
            const std::string& _fragmentProgramFile) override;
    };

}

#endif
