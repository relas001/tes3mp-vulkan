#ifndef VSGOPENMW_VSGUTIL_BLOCKCOMPRESS_H
#define VSGOPENMW_VSGUTIL_BLOCKCOMPRESS_H

#include <cstddef>
#include <cstdint>
#include <vector>

namespace vsgUtil
{
    // CPU encoder and decoder for BC1-BC3 (DXT1, DXT3, DXT5), used for terrain layers that don't fit the array
    // texture and for missing mipmaps. A block is 4x4 pixels, stored as rows of RGBA8.
    enum class BlockFormat
    {
        BC1,
        BC2,
        BC3,
    };

    inline size_t blockBytes(BlockFormat format) { return format == BlockFormat::BC1 ? 8 : 16; }

    void decodeBlock(BlockFormat format, const uint8_t* block, uint8_t out[16][4]);

    // BC1 has no alpha here, it's dropped
    void encodeBlock(BlockFormat format, const uint8_t in[16][4], uint8_t* block);

    // Several times faster but less exact, for mipmaps that are made during the game. Pixels of BC1 with an alpha below
    // 128 become transparent.
    void encodeBlockFast(BlockFormat format, const uint8_t in[16][4], uint8_t* block);

    // Turns a block into another format. The colors survive BC2/BC3 to BC1 without loss.
    void transcodeBlock(BlockFormat from, BlockFormat to, const uint8_t* src, uint8_t* dst);

    // Returns blocksX * 4 by blocksY * 4 pixels
    std::vector<uint8_t> decodeBlocks(BlockFormat format, const uint8_t* data, uint32_t blocksX, uint32_t blocksY);

    // Blocks at the border that are not complete repeat the last pixels
    void encodeBlocks(BlockFormat format, const uint8_t* rgba, uint32_t width, uint32_t height, uint8_t* blocks);
}

#endif
