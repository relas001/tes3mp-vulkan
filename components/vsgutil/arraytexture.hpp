#ifndef VSGOPENMW_VSGUTIL_ARRAYTEXTURE_H
#define VSGOPENMW_VSGUTIL_ARRAYTEXTURE_H

#include <cstddef>
#include <cstdint>
#include <vector>

#include <vsg/core/Data.h>

namespace vsgUtil
{
    struct ArrayTextureImage
    {
        vsg::ref_ptr<vsg::Data> data;
        // The alpha channel is needed
        bool alpha = false;
    };

    struct ArrayTextureLimits
    {
        size_t arrays = 4;
        size_t layers = 2048; // of one array texture
        size_t bytes = size_t(1) << 30;
    };

    struct ArrayTextures
    {
        // Where an image is, the array is -1 if its format is not supported
        struct Slot
        {
            int32_t array = -1;
            int32_t layer = 0;
        };

        vsg::DataList arrays;
        std::vector<Slot> slots;
    };

    /*
     * A shader can only use a limited number of textures, so images with the same size and format are copied into one
     * array texture. If there are too many sizes or too much data, some images are scaled.
     */
    ArrayTextures createArrayTextures(const std::vector<ArrayTextureImage>& images, const ArrayTextureLimits& limits);
}

#endif
