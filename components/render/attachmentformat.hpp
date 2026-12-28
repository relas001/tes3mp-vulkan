#ifndef VSGOPENMW_RENDER_ATTACHMENTFORMAT_H
#define VSGOPENMW_RENDER_ATTACHMENTFORMAT_H

#include <vsg/vk/vulkan.h>

namespace Render
{
    /*
     * Ensures render pass compatibility.
     * VUID-vkCmdDrawIndexed-renderPass-02684
     */
    const auto compatibleColorFormat = VK_FORMAT_B8G8R8A8_UNORM; // = SDL_GetWindowSurfaceFormat(
    const auto compatibleDepthFormat = VK_FORMAT_D32_SFLOAT;

    // The world is drawn into the scene, the water textures, the local map and the character preview with the same
    // pipelines, so all of them need the same format. It is set once at the start, depending on HDR.
    inline VkFormat sceneColorFormat = compatibleColorFormat;
}

#endif
