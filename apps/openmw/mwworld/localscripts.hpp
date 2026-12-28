#ifndef GAME_MWWORLD_LOCALSCRIPTS_H
#define GAME_MWWORLD_LOCALSCRIPTS_H

#include <limits>
#include <map>
#include <string>
#include <vector>

#include "ptr.hpp"

namespace MWWorld
{
    class ESMStore;
    class CellStore;
    class RefData;

    /// \brief List of active local scripts
    class LocalScripts
    {
        public:

            /// Results of lookups by name. The scripts run in every frame, so it pays off to remember them.
            struct Lookup
            {
                void* mCompiled = nullptr; ///< see MWBase::ScriptManager::run
                unsigned int mPacketRevision = 0; ///< see mwmp::Main::getPacketScriptRevision
                bool mSendsPackets = false;
            };

            using Script = std::pair<const std::string, Lookup>;

        private:

            struct Entry
            {
                Script* mScript; // null if the script was removed
                Ptr mPtr;
            };

            // Scripts can be added and removed while they are being executed. New ones go to the end, removed ones stay
            // until the next iteration starts.
            std::vector<Entry> mScripts;
            std::map<std::string, Lookup> mNames;

            // Index of the next script. Like the end of a list, sEnd stays the end if a script is added.
            static constexpr std::size_t sEnd = std::numeric_limits<std::size_t>::max();
            std::size_t mNext = sEnd;
            const MWWorld::ESMStore& mStore;

            void skipRemoved();
            void remove (std::size_t index);

        public:

            LocalScripts (const MWWorld::ESMStore& store);

            void startIteration();
            ///< Set the iterator to the begin of the script list.

            bool getNext(Script*& script, Ptr& ptr);
            ///< Get next local script. The pointer stays valid, even if the script is removed.
            /// @return Did we get a script?

            void add (const std::string& scriptName, const Ptr& ptr);
            ///< Add script to collection of active local scripts.

            void addCell (CellStore *cell);
            ///< Add all local scripts in a cell.

            void clear();
            ///< Clear active local scripts collection.

            void clearCell (CellStore *cell);
            ///< Remove all scripts belonging to \a cell.
            
            void remove (RefData *ref);

            void remove (const Ptr& ptr);
            ///< Remove script for given reference (ignored if reference does not have a script listed).
    };
}

#endif
