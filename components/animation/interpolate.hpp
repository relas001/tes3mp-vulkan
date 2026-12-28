#ifndef VSGOPENMW_ANIMATION_INTERPOLATE_H
#define VSGOPENMW_ANIMATION_INTERPOLATE_H

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#include <vsg/maths/quat.h>
#include <vsg/maths/transform.h>

#include <components/misc/prefetch.hpp>

#include "channel.hpp"

namespace Anim
{
    // Sorted keys in a contiguous array. It behaves like std::map<float, T>, but the search is much faster because
    // the keys are next to each other in memory.
    template <typename T>
    class Keys
    {
    public:
        using value_type = std::pair<float, T>;
        using const_iterator = typename std::vector<value_type>::const_iterator;
        using const_reverse_iterator = typename std::vector<value_type>::const_reverse_iterator;

        T& operator[](float time)
        {
            auto it = std::lower_bound(mKeys.begin(), mKeys.end(), time, less);
            if (it == mKeys.end() || time < it->first)
                it = mKeys.insert(it, value_type(time, T()));
            return it->second;
        }
        const_iterator lower_bound(float time) const { return std::lower_bound(mKeys.begin(), mKeys.end(), time, less); }

        // Only looks at the key under the cursor and at the next one, as time usually moves forward. Returns end()
        // if it's another one.
        const_iterator hinted(float time, uint32_t& cursor) const
        {
            const size_t count = mKeys.size();
            for (size_t i = cursor; i <= size_t(cursor) + 1 && i < count; ++i)
            {
                if (i > 0 && less(mKeys[i - 1], time) && !less(mKeys[i], time))
                {
                    cursor = static_cast<uint32_t>(i);
                    return mKeys.begin() + static_cast<std::ptrdiff_t>(i);
                }
            }
            return mKeys.end();
        }

        // Loads the keys that hinted() is going to read
        void prefetch(uint32_t cursor) const
        {
            const size_t count = mKeys.size();
            if (count == 0)
                return;
            const size_t first = std::min<size_t>(cursor > 0 ? cursor - 1 : 0, count - 1);
            const size_t last = std::min<size_t>(first + 2, count - 1);
            Misc::prefetch(&mKeys[first]);
            Misc::prefetch(reinterpret_cast<const char*>(&mKeys[last]) + sizeof(value_type) - 1);
        }

        const_iterator begin() const { return mKeys.begin(); }
        const_iterator end() const { return mKeys.end(); }
        const_reverse_iterator rbegin() const { return mKeys.rbegin(); }
        size_t size() const { return mKeys.size(); }
        bool empty() const { return mKeys.empty(); }

    private:
        static bool less(const value_type& key, float time) { return key.first < time; }

        std::vector<value_type> mKeys;
    };

    /*
     * Provides interpolation function interface.
     */
    template <typename T>
    struct Interpolate
    {
        using value_type = T;
        inline T access(const T& t) const { return t; }
        inline T operator()(const T& a, const T& b, float fraction) const = delete;
    };

    /*
     * Applies interpolation function to a keyframe container.
     */
    template <typename Map, typename Func>
    inline typename Func::value_type t_interpolate(const Map& keys, const Func& interpolator, float time)
    {
        if (time <= keys.begin()->first)
            return interpolator.access(keys.begin()->second);
        auto it = keys.lower_bound(time);
        if (it != keys.end())
        {
            auto prev = it;
            --prev;
            float fraction = (time - prev->first) / (it->first - prev->first);
            return interpolator(prev->second, it->second, fraction);
        }
        else
            return interpolator.access(keys.rbegin()->second);
    }

    // Checks the cursor before anything else. Even reading the first key would be a cache miss in long animations.
    template <typename Map, typename Func>
    inline typename Func::value_type t_interpolate(const Map& keys, const Func& interpolator, float time, uint32_t& cursor)
    {
        auto it = keys.hinted(time, cursor);
        if (it == keys.end())
        {
            if (time <= keys.begin()->first)
                return interpolator.access(keys.begin()->second);
            it = keys.lower_bound(time);
            cursor = static_cast<uint32_t>(it - keys.begin());
            if (it == keys.end())
                return interpolator.access(keys.rbegin()->second);
        }
        auto prev = it;
        --prev;
        float fraction = (time - prev->first) / (it->first - prev->first);
        return interpolator(prev->second, it->second, fraction);
    }

    /*
     * Implements interpolation functions.
     */
    template <typename T>
    class Flip : public Interpolate<T>, public Channel<T>
    {
    public:
        Keys<T> keys;
        T value(float time) const override { return t_interpolate(keys, *this, time); }
        T valueAt(float time, uint32_t& cursor) const override { return t_interpolate(keys, *this, time, cursor); }
        void prefetchKeys(uint32_t cursor) const override { keys.prefetch(cursor); }
        inline T operator()(const T& a, const T& b, float fraction) const { return fraction > 0.5f ? b : a; }
    };
    template <typename T>
    class Linear : public Interpolate<T>, public Channel<T>
    {
    public:
        Keys<T> keys;
        T value(float time) const override { return t_interpolate(keys, *this, time); }
        T valueAt(float time, uint32_t& cursor) const override { return t_interpolate(keys, *this, time, cursor); }
        void prefetchKeys(uint32_t cursor) const override { keys.prefetch(cursor); }
        inline T operator()(const T& a, const T& b, float fraction) const { return vsg::mix(a, b, fraction); }
    };
    template <typename T>
    class CubicHermiteSpline : public Interpolate<T>, public Channel<T>
    {
    public:
        struct Data
        {
            T value;
            T inTan;
            T outTan;
        };
        Keys<Data> keys;
        T value(float time) const override { return t_interpolate(keys, *this, time); }
        T valueAt(float time, uint32_t& cursor) const override { return t_interpolate(keys, *this, time, cursor); }
        void prefetchKeys(uint32_t cursor) const override { keys.prefetch(cursor); }
        inline T access(const Data& data) const { return data.value; }
        inline T operator()(const Data& a, const Data& b, float t) const
        {
            auto t2 = t * t;
            auto t3 = t2 * t;
            auto b1 = 2.f * t3 - 3.f * t2 + 1;
            auto b2 = -2.f * t3 + 3.f * t2;
            auto b3 = t3 - 2.f * t2 + t;
            auto b4 = t3 - t2;
            return a.value * b1 + b.value * b2 + a.outTan * b3 + b.inTan * b4;
        }
    };
    template <>
    class CubicHermiteSpline<vsg::quat> : public Interpolate<vsg::quat>, public Channel<vsg::quat>
    {
    public:
        Keys<vsg::quat> keys;
        vsg::quat value(float time) const override { return t_interpolate(keys, *this, time); }
        vsg::quat valueAt(float time, uint32_t& cursor) const override { return t_interpolate(keys, *this, time, cursor); }
        void prefetchKeys(uint32_t cursor) const override { keys.prefetch(cursor); }
        inline vsg::quat operator()(const vsg::quat& a, const vsg::quat& b, float fraction) const
        {
            return vsg::mix(a, b, fraction);
        }
    };
}

#endif
