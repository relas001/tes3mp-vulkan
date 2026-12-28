#include "window.hpp"

#include <vector>

#include <SDL_vulkan.h>

namespace vsgAdapters::sdl
{
    Window::Window(SDL_Window* window, vsg::ref_ptr<vsg::WindowTraits> traits)
        : vsg::WindowAdapter(vsg::ref_ptr<vsg::Surface>(), traits)
        , mWindow(window)
    {
        unsigned int extensionCount = 0;
        SDL_Vulkan_GetInstanceExtensions(window, &extensionCount, nullptr);
        std::vector<const char*> extensionNames(extensionCount);
        SDL_Vulkan_GetInstanceExtensions(window, &extensionCount, extensionNames.data());

        for (const char* name : extensionNames)
            _traits->instanceExtensionNames.push_back(name);
        windowVisible = true;
        windowValid = true;
    }

    // A minimized window has no size in Windows, and there is no swapchain without a size. The window counts as
    // invisible then, and nothing is drawn until it is called again and the window is back.
    void Window::resize()
    {
        VkSurfaceCapabilitiesKHR capabilities{};
        const bool empty = vkGetPhysicalDeviceSurfaceCapabilitiesKHR(*_physicalDevice, *_surface, &capabilities) == VK_SUCCESS
            && (capabilities.currentExtent.width == 0 || capabilities.currentExtent.height == 0);
        if (!empty)
            vsg::WindowAdapter::resize();
        else if (windowVisible)
            vkDeviceWaitIdle(*_device); // no frame will wait for the last one
        windowVisible = !empty;
    }

    void Window::_initSurface()
    {
        VkSurfaceKHR surface;
        if (!SDL_Vulkan_CreateSurface(mWindow, _instance->vk(), &surface))
            throw std::runtime_error("SDL_Vulkan_CreateSurface failed");
        _surface = vsg::Surface::create(surface, _instance);
    }
}
