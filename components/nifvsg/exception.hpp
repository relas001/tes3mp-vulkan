#ifndef OPENMW_COMPONENTS_NIFVSG_EXCEPTION_HPP
#define OPENMW_COMPONENTS_NIFVSG_EXCEPTION_HPP

#include <stdexcept>
#include <string>

namespace NifVsg
{
    struct Exception : std::runtime_error
    {
        explicit Exception(const std::string& message, const std::string& path)
            : std::runtime_error("NIFFile Error: " + message + " when reading " + path)
        {
        }
    };
}

#endif
