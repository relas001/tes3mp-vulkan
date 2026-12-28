#ifndef OPENMW_MWPHYSICS_STANDINGQUERIES_H
#define OPENMW_MWPHYSICS_STANDINGQUERIES_H

#include "trace.h"

#include <LinearMath/btVector3.h>

#include <cstddef>
#include <optional>
#include <vector>

namespace MWPhysics
{
    struct Bounds
    {
        btVector3 mMin;
        btVector3 mMax;

        bool operator==(const Bounds& other) const { return mMin == other.mMin && mMax == other.mMax; }

        // Also true if one of the numbers is NaN
        bool overlaps(const Bounds& other) const
        {
            for (int i = 0; i < 3; ++i)
                if (mMax[i] < other.mMin[i] || mMin[i] > other.mMax[i])
                    return false;
            return true;
        }
    };

    // The places where collision objects were added, moved or removed. The changes are numbered, so every actor
    // knows which of them are new for it.
    class WorldChanges
    {
    public:
        void add(const Bounds& bounds)
        {
            // Loading a cell adds thousands of objects
            if (mBounds.size() >= 512)
                addEverything();
            mBounds.push_back(bounds);
        }

        void addEverything()
        {
            mBegin = getEnd() + 1;
            mBounds.clear();
        }

        // All actors that took part in the last step know the changes from before it
        void startStep()
        {
            if (mStepStart > mBegin)
            {
                mBounds.erase(mBounds.begin(), mBounds.begin() + (mStepStart - mBegin));
                mBegin = mStepStart;
            }
            mStepStart = getEnd();
        }

        std::size_t getBegin() const { return mBegin; }
        std::size_t getEnd() const { return mBegin + mBounds.size(); }
        const Bounds& get(std::size_t number) const { return mBounds[number - mBegin]; }

    private:
        std::vector<Bounds> mBounds;
        std::size_t mBegin = 0;
        std::size_t mStepStart = 0;
    };

    // Many actors stand still and ask the collision world for the same things in every step. The answers stay the same
    // until something changes around them.
    class StandingQueries
    {
    public:
        struct Place
        {
            osg::Vec3f mPosition;
            Bounds mBounds;
        };

        struct Trace
        {
            osg::Vec3f mFrom;
            osg::Vec3f mTo;
            Bounds mBounds;
            ActorTracer mResult;
        };

        // Where the actor isn't stuck in anything
        std::optional<Place> mFreePlace;
        std::optional<Trace> mGround;
        std::optional<Trace> mAbove;

        void forget()
        {
            mFreePlace.reset();
            mGround.reset();
            mAbove.reset();
        }

        // Forgets everything that can be different now
        void update(const WorldChanges& changes)
        {
            if (mKnownChanges < changes.getBegin())
                forget();
            else
                for (std::size_t i = mKnownChanges; i < changes.getEnd(); ++i)
                {
                    forgetAt(mFreePlace, changes.get(i));
                    forgetAt(mGround, changes.get(i));
                    forgetAt(mAbove, changes.get(i));
                }
            mKnownChanges = changes.getEnd();
        }

    private:
        std::size_t mKnownChanges = 0;

        template <class Query>
        static void forgetAt(std::optional<Query>& query, const Bounds& change)
        {
            if (query && query->mBounds.overlaps(change))
                query.reset();
        }
    };
}

#endif
