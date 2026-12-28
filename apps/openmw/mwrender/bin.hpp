#ifndef VSGOPENMW_MWRENDER_BIN_H
#define VSGOPENMW_MWRENDER_BIN_H

namespace MWRender
{
    enum Bin
    {
        Bin_DepthSorted = 0,
        Bin_Compute = 1,
        Bin_FirstPerson = 2, // the first person model, see vsgUtil::SetProjection::deferBin
        Bin_SunGlare = 3,
        Bin_SunQuery = 4, // visibility of the sun
        Bin_TransparentActor = 5 // characters with chameleon or invisibility, see setTransparency
    };
}

#endif
