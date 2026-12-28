#ifndef COMPONENTS_FILES_CONVERSION_HPP
#define COMPONENTS_FILES_CONVERSION_HPP

#include <filesystem>
#include <string>
#include <string_view>

namespace Files
{
    std::string pathToUnicodeString(const std::filesystem::path& path);

    std::filesystem::path pathFromUnicodeString(std::string_view path);
}

#endif
