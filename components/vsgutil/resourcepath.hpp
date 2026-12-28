#ifndef VSGOPENMW_VSGUTIL_RESOURCEPATH_H
#define VSGOPENMW_VSGUTIL_RESOURCEPATH_H

#include <algorithm>
#include <string>

#include <vsg/io/Path.h>

namespace vsgUtil
{
    // The names of resources in archives and models are bytes in any encoding. vsg::Path is UTF-16 on Windows and takes
    // strings for UTF-8, which damages other names. So every byte becomes a character of its own there.
    inline vsg::Path toPath(const std::string& name)
    {
#ifdef _WIN32
        std::wstring path(name.size(), L'\0');
        std::transform(name.begin(), name.end(), path.begin(), [](char c) { return static_cast<unsigned char>(c); });
        return vsg::Path(path);
#else
        return vsg::Path(name);
#endif
    }

    inline std::string toName(const vsg::Path& path)
    {
#ifdef _WIN32
        const std::wstring wide = path.wstring();
        std::string name(wide.size(), '\0');
        std::transform(wide.begin(), wide.end(), name.begin(), [](wchar_t c) { return static_cast<char>(c); });
        return name;
#else
        return path.string();
#endif
    }
}

#endif
