#ifndef VSGOPENMW_VSGUTIL_COMPILEPRIORITY_H
#define VSGOPENMW_VSGUTIL_COMPILEPRIORITY_H

#include <thread>

namespace vsgUtil
{
    // Background threads let this thread compile first, see CompileContext::compile
    void setCompileMainThread(std::thread::id id);
}

#endif
