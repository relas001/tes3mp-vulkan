#ifndef VSGOPENMW_RESOURCE_SHADERSETTINGS_H
#define VSGOPENMW_RESOURCE_SHADERSETTINGS_H

#include <components/vsgutil/virtualfile.hpp>

namespace Resource
{
    class ShaderSettings : public vsgUtil::VirtualFiles
    {
    public:
        ShaderSettings();

        // The device supports gl_ClipDistance. Set by Engine before the ResourceSystem is created.
        static bool sClipDistance;
    };
}

#endif
