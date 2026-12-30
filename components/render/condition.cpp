#include "condition.hpp"

#include <vsg/state/Buffer.h>
#include <vsg/vk/Device.h>

namespace Render
{
    namespace
    {
        PFN_vkCmdBeginConditionalRenderingEXT sBegin = nullptr;
        PFN_vkCmdEndConditionalRenderingEXT sEnd = nullptr;
        thread_local const VkConditionalRenderingBeginInfoEXT* sActive = nullptr;
    }

    bool Condition::sSupported = false;

    void Condition::load(const vsg::Device& device)
    {
        device.getProcAddr(sBegin, "vkCmdBeginConditionalRenderingEXT");
        device.getProcAddr(sEnd, "vkCmdEndConditionalRenderingEXT");
    }

    Condition::Condition(vsg::CommandBuffer& commands, const vsg::Buffer& buffer, VkDeviceSize offset)
        : mCommands(commands)
    {
        mInfo.sType = VK_STRUCTURE_TYPE_CONDITIONAL_RENDERING_BEGIN_INFO_EXT;
        mInfo.buffer = buffer.vk(commands.deviceID);
        mInfo.offset = offset;
        sBegin(mCommands, &mInfo);
        sActive = &mInfo;
    }

    Condition::~Condition()
    {
        sEnd(mCommands);
        sActive = nullptr;
    }

    Condition::Pause::Pause(vsg::CommandBuffer& commands)
        : mCommands(commands)
        , mPaused(sActive)
    {
        if (mPaused)
            sEnd(mCommands);
        sActive = nullptr;
    }

    Condition::Pause::~Pause()
    {
        if (mPaused)
            sBegin(mCommands, mPaused);
        sActive = mPaused;
    }
}
