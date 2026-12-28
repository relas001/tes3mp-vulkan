#include "l10n.hpp"

#include <components/debug/debuglog.hpp>
#include <components/misc/stringops.hpp>
#include <components/vfs/manager.hpp>

namespace
{
    std::string trim(const std::string& text)
    {
        const size_t first = text.find_first_not_of(" \t\r\n");
        if (first == std::string::npos)
            return std::string();
        return text.substr(first, text.find_last_not_of(" \t\r\n") - first + 1);
    }

    // "Some \"text\"\nin two lines" -> the text itself. Text without quotes is returned as it is.
    std::string unquote(const std::string& value)
    {
        if (value.empty() || value[0] != '"')
            return value;

        std::string text;
        for (size_t i = 1; i < value.size() && value[i] != '"'; ++i)
        {
            if (value[i] == '\\' && i + 1 < value.size())
            {
                ++i;
                text += value[i] == 'n' ? '\n' : value[i];
            }
            else
                text += value[i];
        }
        return text;
    }
}

namespace L10n
{
    std::string getLanguageCode(const std::string& setting, ToUTF8::FromType encoding)
    {
        std::string language = Misc::StringUtils::lowerCaseUtf8(setting);

        if (language.empty() || language == "auto")
            return encoding == ToUTF8::WINDOWS_1251 ? "ru" : "en";
        if (language == "english" || language == "английский")
            return "en";
        if (language == "russian" || language == "русский")
            return "ru";

        return language;
    }

    Storage::Storage(const VFS::Manager& vfs, const std::string& language)
        : mVFS(vfs)
        , mLanguage(language)
    {
    }

    std::string Storage::get(const std::string& context, const std::string& key)
    {
        auto found = mContexts.find(context);
        if (found == mContexts.end())
        {
            Strings strings;
            load(context, "en", strings);
            if (mLanguage != "en")
                load(context, mLanguage, strings);
            found = mContexts.emplace(context, std::move(strings)).first;
        }

        const auto text = found->second.find(key);
        return text != found->second.end() ? text->second : key;
    }

    // Only the simple part of YAML is supported: "Key: text" and comments
    void Storage::load(const std::string& context, const std::string& language, Strings& strings) const
    {
        const std::string path = "l10n/" + context + "/" + language + ".yaml";
        if (!mVFS.exists(path))
            return;

        try
        {
            Files::IStreamPtr stream = mVFS.get(path);
            std::string line;
            while (std::getline(*stream, line))
            {
                line = trim(line);
                const size_t colon = line.find(':');
                if (line.empty() || line[0] == '#' || colon == std::string::npos)
                    continue;

                strings[trim(line.substr(0, colon))] = unquote(trim(line.substr(colon + 1)));
            }
        }
        catch (const std::exception& e)
        {
            Log(Debug::Error) << "Error: Failed to read " << path << ": " << e.what();
        }
    }
}
