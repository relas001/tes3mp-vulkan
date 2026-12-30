#ifndef VSGOPENMW_RENDER_CONDITION_H
#define VSGOPENMW_RENDER_CONDITION_H

#include <vsg/vk/CommandBuffer.h>

namespace vsg
{
    class Buffer;
    class Device;
}

namespace Render
{
    // While this object exists, the graphics card skips the recorded draw calls and compute shaders if a number in a
    // buffer is 0 (VK_EXT_conditional_rendering). It has to begin and end outside of render passes or in the same one.
    class Condition
    {
    public:
        // Set before the device is created
        static bool sSupported;
        // Has to be called once before the first condition
        static void load(const vsg::Device& device);

        Condition(vsg::CommandBuffer& commands, const vsg::Buffer& buffer, VkDeviceSize offset);
        ~Condition();
        Condition(const Condition&) = delete;
        Condition& operator=(const Condition&) = delete;

        // Vulkan doesn't allow a condition inside of another one. This one ends the condition that the thread is
        // recording, if there is one, and begins it again afterwards.
        class Pause
        {
        public:
            explicit Pause(vsg::CommandBuffer& commands);
            ~Pause();
            Pause(const Pause&) = delete;
            Pause& operator=(const Pause&) = delete;

        private:
            vsg::CommandBuffer& mCommands;
            const VkConditionalRenderingBeginInfoEXT* mPaused;
        };

    private:
        vsg::CommandBuffer& mCommands;
        VkConditionalRenderingBeginInfoEXT mInfo = {};
    };
}

#endif
