#ifndef OPENMW_COMPONENTS_MISC_DEBUGSWITCH_H
#define OPENMW_COMPONENTS_MISC_DEBUGSWITCH_H

#include <cstdlib>
#include <string_view>

namespace Misc
{
    // Turns off techniques of the renderer to find the one a graphics driver has trouble with, for example
    // TES3MP_OFF=occlusion,lightgrid. The picture has to stay the same without them. The names are listed in the README.
    inline bool isSwitchedOff(std::string_view name)
    {
        const char* value = std::getenv("TES3MP_OFF");
        std::string_view list = value ? value : "";
        while (!list.empty())
        {
            const size_t end = list.find_first_of(", ");
            if (list.substr(0, end) == name)
                return true;
            if (end == std::string_view::npos)
                break;
            list.remove_prefix(end + 1);
        }
        return false;
    }
}

#endif
