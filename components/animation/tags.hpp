#ifndef VSGOPENMW_ANIMATION_TAGS_H
#define VSGOPENMW_ANIMATION_TAGS_H

#include <algorithm>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <components/vsgutil/attachable.hpp>

namespace Anim
{
    /*
     * Annotates time track.
     */
    class Tags : public vsgUtil::Attachable<Tags>
    {
    public:
        static const std::string sAttachKey;
        auto begin() const noexcept { return mTags.begin(); }
        auto end() const noexcept { return mTags.end(); }
        auto rbegin() const noexcept { return mTags.rbegin(); }
        auto rend() const noexcept { return mTags.rend(); }
        auto lowerBound(float time) const { return mTags.lower_bound(time); }
        auto upperBound(float time) const { return mTags.upper_bound(time); }
        void emplace(float time, std::string&& textKey)
        {
            const auto separator = textKey.find(": ");
            if (separator != std::string::npos)
                mGroups.emplace(textKey.substr(0, separator));
            mTags.emplace(time, std::move(textKey));
            std::lock_guard lock(mRangeMutex);
            mRanges.clear();
        }
        bool empty() const noexcept { return mTags.empty(); }
        auto findGroup(std::string_view group) const
        {
            auto matchGroup = [&group](const std::multimap<float, std::string>::value_type& value) -> bool {
                return value.second.compare(0, group.size(), group) == 0
                    && value.second.compare(group.size(), 2, ": ") == 0;
            };
            return std::find_if(mTags.begin(), mTags.end(), matchGroup);
        }
        bool hasGroup(std::string_view group) const { return mGroups.count(group) > 0; }
        using ConstIterator = std::multimap<float, std::string>::const_iterator;

        const std::set<std::string, std::less<>>& getGroups() const { return mGroups; }

        // Caches the search of Play::reset. The keys don't change after loading, so the result is always the same.
        // It's worth it because every NPC with a torch starts the torch group again in every frame.
        struct Range
        {
            bool found = false;
            float startTime = 0.f;
            float stopTime = 0.f;
            // "group: loop start" (true) and "group: loop stop" (false) between the end and the start of the group,
            // in the order in which reset() finds them
            std::vector<std::pair<float, bool>> loopKeys;
        };
        // The reference is valid as long as the keys don't change
        template <class Search>
        const Range& findRange(
            std::string_view group, std::string_view start, std::string_view stop, Search&& search) const
        {
            std::lock_guard lock(mRangeMutex);
            auto found = mRanges.find(RangeName<std::string_view>{ group, start, stop });
            if (found == mRanges.end())
                found = mRanges
                            .emplace(RangeName<std::string>{ std::string(group), std::string(start), std::string(stop) },
                                search())
                            .first;
            return found->second;
        }

    private:
        template <class String>
        struct RangeName
        {
            String group;
            String start;
            String stop;
        };
        struct RangeLess
        {
            using is_transparent = void;
            template <class A, class B>
            bool operator()(const RangeName<A>& a, const RangeName<B>& b) const
            {
                if (int order = std::string_view(a.group).compare(b.group))
                    return order < 0;
                if (int order = std::string_view(a.start).compare(b.start))
                    return order < 0;
                return std::string_view(a.stop) < std::string_view(b.stop);
            }
        };

        std::set<std::string, std::less<>> mGroups;
        std::multimap<float, std::string> mTags;
        mutable std::mutex mRangeMutex;
        mutable std::map<RangeName<std::string>, Range, RangeLess> mRanges;
    };
}

#endif
