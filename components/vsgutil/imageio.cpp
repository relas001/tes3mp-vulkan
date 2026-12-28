#include "imageio.hpp"

#include <iostream>
#include <sstream>

#include <vsg/io/mem_stream.h>
#include <vsg/io/read.h>
#include <vsg/io/write.h>
#include <vsgXchange/images.h>

#include "readimage.hpp"

namespace
{
    vsg::ref_ptr<vsg::Options> rwOptions(const char* ext)
    {
        auto options = vsg::Options::create();
        options->extensionHint = ext;
        options->readerWriters = { vsgXchange::stbi::create() };
        return options;
    }
}
namespace vsgUtil
{
    vsg::ref_ptr<vsg::Data> readImageFromMemory(const std::vector<char>& encoded)
    {
        vsg::mem_stream in(reinterpret_cast<const uint8_t*>(encoded.data()), encoded.size());
        vsgXchange::stbi stbi;
        // The type is recognised by the content
        auto obj = stbi.read(in, rwOptions(".png"));
        if (obj)
        {
            if (auto data = obj->cast<vsg::Data>())
            {
                data->properties.format = withoutSrgb(data->properties.format);
                return vsg::ref_ptr<vsg::Data>(data);
            }
        }
        std::cerr << "!readImageFromMemory(size=" << encoded.size() << ")" << std::endl;
        return {};
    }

    std::vector<char> writeImageToMemory(vsg::ref_ptr<vsg::Data> data, const char* ext)
    {
        std::ostringstream out;
        vsgXchange::stbi stbi;
        auto result = stbi.write(data, out, rwOptions(ext));
        if (!result)
        {
            std::cerr << "!writeImageToMemory(size=" << data->dataSize() << ")" << std::endl;
            return {};
        }
        else
        {
            std::string dataStr = out.str();
            return std::vector<char>(dataStr.begin(), dataStr.end());
        }
    }
}
