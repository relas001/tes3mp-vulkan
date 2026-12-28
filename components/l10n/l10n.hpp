#ifndef COMPONENTS_L10N_L10N_H
#define COMPONENTS_L10N_L10N_H

#include <map>
#include <string>

#include <components/to_utf8/to_utf8.hpp>

namespace VFS
{
    class Manager;
}

namespace L10n
{
    /// Turns the "language" setting into a language code. It can be "auto", a code ("en") or a full name
    /// ("English"). "auto" goes by the encoding of the game files.
    std::string getLanguageCode(const std::string& setting, ToUTF8::FromType encoding);

    /// Captions that the game files don't have. They are stored one file per language:
    /// l10n/<context>/en.yaml, l10n/<context>/ru.yaml and so on.
    class Storage
    {
    public:
        Storage(const VFS::Manager& vfs, const std::string& language);

        /// Strings missing from the chosen language are taken from English.
        /// @return the key itself if there is no such string at all
        std::string get(const std::string& context, const std::string& key);

    private:
        typedef std::map<std::string, std::string> Strings;

        void load(const std::string& context, const std::string& language, Strings& strings) const;

        const VFS::Manager& mVFS;
        std::string mLanguage;
        std::map<std::string, Strings> mContexts;
    };
}

#endif
