#ifndef OPENMW_COMPONENTS_ESM_REFID_H
#define OPENMW_COMPONENTS_ESM_REFID_H

#include <string>

namespace ESM
{
    // Newer OpenMW has a separate type for record ids. Here they are plain strings.
    struct RefId : std::string
    {
        using std::string::string;

        RefId() = default;
        RefId(const std::string& id) : std::string(id) {}
        RefId(std::string&& id) : std::string(std::move(id)) {}

        const std::string& getRefIdString() const { return *this; }

        static RefId stringRefId(const std::string& id) { return RefId(id); }
    };

    // There is only one worldspace here, so mWorldspace stays empty.
    struct ExteriorCellLocation
    {
        int mX = 0;
        int mY = 0;
        RefId mWorldspace;

        ExteriorCellLocation() = default;
        ExteriorCellLocation(int x, int y) : mX(x), mY(y) {}
        ExteriorCellLocation(int x, int y, const RefId& worldspace)
            : mX(x), mY(y), mWorldspace(worldspace) {}

        bool operator<(const ExteriorCellLocation& rhs) const
        {
            if (mX != rhs.mX) return mX < rhs.mX;
            if (mY != rhs.mY) return mY < rhs.mY;
            return mWorldspace < rhs.mWorldspace;
        }

        bool operator==(const ExteriorCellLocation& rhs) const
        {
            return mX == rhs.mX && mY == rhs.mY && mWorldspace == rhs.mWorldspace;
        }
    };
}

#endif
