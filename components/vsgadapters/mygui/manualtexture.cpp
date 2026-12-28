#include "manualtexture.hpp"

#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string>

#include <MyGUI_RenderManager.h>

namespace vsgAdapters::mygui
{
    MyGUI::PixelFormat format(VkFormat vk)
    {
        switch (vk)
        {
            case VK_FORMAT_R8G8B8A8_UNORM:
            case VK_FORMAT_B8G8R8A8_UNORM: // converted by fillManualTexture
            case VK_FORMAT_B8G8R8A8_SRGB:
                return MyGUI::PixelFormat::R8G8B8A8;
            case VK_FORMAT_R8G8B8_UNORM:
                return MyGUI::PixelFormat::R8G8B8;
            default:
                throw std::runtime_error("!MyGUI::PixelFormat(VkFormat=" + std::to_string(vk) + ")");
        }
    }

    bool compatible(MyGUI::ITexture* tex, vsg::ref_ptr<vsg::Data> data)
    {
        auto pf = format(data->properties.format);
        return tex->getFormat() == pf && static_cast<uint32_t>(tex->getWidth()) == data->width()
            && static_cast<uint32_t>(tex->getHeight()) == data->height();
    }

    void fillManualTexture(MyGUI::ITexture* tex, vsg::ref_ptr<vsg::Data> data)
    {
        if (compatible(tex, data))
        {
            auto* dst = reinterpret_cast<unsigned char*>(tex->lock(MyGUI::TextureUsage::Write));
            const auto vk = data->properties.format;
            if (vk == VK_FORMAT_B8G8R8A8_UNORM || vk == VK_FORMAT_B8G8R8A8_SRGB)
            {
                // Swap red and blue. This is a screenshot for the loading screen, its alpha has no meaning.
                const auto* src = static_cast<const unsigned char*>(data->dataPointer());
                const size_t pixels = data->dataSize() / 4;
                for (size_t i = 0; i < pixels; ++i)
                {
                    uint32_t pixel;
                    std::memcpy(&pixel, src + i * 4, 4);
                    pixel = ((pixel >> 16) & 0xffu) | (pixel & 0xff00u) | ((pixel & 0xffu) << 16) | 0xff000000u;
                    std::memcpy(dst + i * 4, &pixel, 4);
                }
            }
            else
                std::memcpy(dst, data->dataPointer(), data->dataSize());
            tex->unlock();
        }
    }

    MyGUI::ITexture* createManualTexture(
        const std::string& name, vsg::ref_ptr<vsg::Data> data, MyGUI::TextureUsage usage)
    {
        auto texture = MyGUI::RenderManager::getInstance().createTexture(name);
        texture->createManual(data->width(), data->height(), usage, format(data->properties.format));
        fillManualTexture(texture, data);
        return texture;
    }

    void createOrUpdateManualTexture(MyGUI::ITexture*& tex, const std::string& name, vsg::ref_ptr<vsg::Data> data)
    {
        if (tex && !compatible(tex, data))
        {
            MyGUI::RenderManager::getInstance().destroyTexture(tex);
            tex = {};
        }
        if (!tex)
            tex = createManualTexture(name, data, MyGUI::TextureUsage::Dynamic);
        else
            fillManualTexture(tex, data);
    }
}
