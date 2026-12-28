#ifndef VSGOPENMW_MWRENDER_MASK_H
#define VSGOPENMW_MWRENDER_MASK_H

#include <vsg/core/Mask.h>

namespace MWRender
{
    enum Mask : vsg::Mask
    {
        // object masks
        Mask_Actor = (1 << 3),
        Mask_Player = (1 << 4),
        Mask_FirstPerson = (1 << 9),
        Mask_Object = (1 << 10),
        Mask_Effect = (1 << 11),
        Mask_Sky = (1 << 12),
        Mask_Terrain = (1 << 13),
        Mask_Water = (1 << 14),

        // view masks
        Mask_GUI = (1 << 15),

        // leaf masks
        Mask_Particle = (1 << 16),

        // For [Water] reflection detail. Static objects, doors and activators have Mask_Static in addition to
        // Mask_Object. The sun is never reflected.
        Mask_Static = (1 << 17),
        Mask_Sun = (1 << 18),
        Mask_Groundcover = (1 << 19),

        // Views of the debugging commands
        Mask_Debug = (1 << 20),
    };
}

#endif
