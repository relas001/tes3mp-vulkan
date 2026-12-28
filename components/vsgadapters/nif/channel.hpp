#ifndef VSGOPENMW_VSGADAPTERS_NIF_CHANNEL_H
#define VSGOPENMW_VSGADAPTERS_NIF_CHANNEL_H

#include <cassert>

#include <components/animation/channel.hpp>
#include <components/nifvsg/data.hpp>

namespace vsgAdapters
{
    // NiFlipController, the number of the texture
    struct FlipChannel : public Anim::Channel<size_t>
    {
        FlipChannel(float d, size_t n)
            : delta(d)
            , numTextures(n)
        {
        }
        size_t value(float time) const override { return static_cast<size_t>(time / delta) % numTextures; }
        float delta;
        size_t numTextures;
    };

    // NiVisController
    struct VisChannel : public Anim::Channel<bool>
    {
        VisChannel(std::shared_ptr<std::map<float, bool>> d)
            : data(d)
        {
            assert(!data->empty());
        }
        std::shared_ptr<std::map<float, bool>> data;
        bool value(float time) const override
        {
            auto iter = data->upper_bound(time);
            if (iter != data->begin())
                --iter;
            return iter->second;
        }
    };
}

#endif
