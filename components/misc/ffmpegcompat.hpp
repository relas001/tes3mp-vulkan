#ifndef OPENMW_COMPONENTS_MISC_FFMPEGCOMPAT_H
#define OPENMW_COMPONENTS_MISC_FFMPEGCOMPAT_H

// ffmpeg 5.1 replaced the channel layout masks with AVChannelLayout. This header has the old functions for the code
// that still uses masks.

#include <bit>
#include <cstddef>
#include <cstdint>

extern "C"
{
#include <libavutil/channel_layout.h>
#include <libavutil/samplefmt.h>
#include <libswresample/swresample.h>
}

#if LIBAVUTIL_VERSION_MAJOR >= 57

inline int av_get_channel_layout_nb_channels(uint64_t mask)
{
    return std::popcount(mask);
}

inline uint64_t av_get_default_channel_layout(int channels)
{
    AVChannelLayout layout;
    av_channel_layout_default(&layout, channels);
    const uint64_t mask = layout.u.mask;
    av_channel_layout_uninit(&layout);
    return mask;
}

inline void av_get_channel_layout_string(char* buf, size_t size, int, uint64_t mask)
{
    AVChannelLayout layout;
    av_channel_layout_from_mask(&layout, mask);
    av_channel_layout_describe(&layout, buf, size);
    av_channel_layout_uninit(&layout);
}

inline SwrContext* swr_alloc_set_opts(SwrContext* s,
    int64_t outLayout, AVSampleFormat outFormat, int outRate,
    int64_t inLayout, AVSampleFormat inFormat, int inRate,
    int logOffset, void* logCtx)
{
    AVChannelLayout out, in;
    av_channel_layout_from_mask(&out, static_cast<uint64_t>(outLayout));
    av_channel_layout_from_mask(&in, static_cast<uint64_t>(inLayout));

    if (swr_alloc_set_opts2(&s, &out, outFormat, outRate, &in, inFormat, inRate, logOffset, logCtx) < 0)
        s = nullptr;

    av_channel_layout_uninit(&out);
    av_channel_layout_uninit(&in);
    return s;
}

#endif
#endif
