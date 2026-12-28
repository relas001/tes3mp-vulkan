#include "conversion.hpp"

// All text in the program is UTF-8. A path made from a plain std::string would use the code page of Windows instead.

std::string Files::pathToUnicodeString(const std::filesystem::path& path)
{
    const std::u8string text = path.u8string();
    return std::string(text.begin(), text.end());
}

std::filesystem::path Files::pathFromUnicodeString(std::string_view path)
{
    return std::filesystem::path(std::u8string(path.begin(), path.end()));
}
