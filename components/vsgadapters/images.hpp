#ifndef VSGOPENMW_VSGADAPTERS_IMAGES_H
#define VSGOPENMW_VSGADAPTERS_IMAGES_H

#include <vsg/io/ReaderWriter.h>

namespace vsgAdapters
{
    /*
     * Reads image files with the readers of vsgXchange. Some files work in the original client but not in vsgXchange,
     * they are converted or corrected first:
     * - DDS without compression, with any number of bits per pixel, without alpha, in grey or with a palette
     * - DDS with a wrong header or with fewer mipmaps than the header says
     * - BMP with 32 bits per pixel, the fourth byte is not alpha there
     */
    class images : public vsg::CompositeReaderWriter
    {
    public:
        explicit images(const vsg::ReaderWriters& children) { readerWriters = children; }

        vsg::ref_ptr<vsg::Object> read(
            std::istream& stream, vsg::ref_ptr<const vsg::Options> options = {}) const override;
    };
}

#endif
