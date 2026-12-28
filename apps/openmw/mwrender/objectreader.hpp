#ifndef GAME_MWRENDER_OBJECTREADER_H
#define GAME_MWRENDER_OBJECTREADER_H

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include <components/esm/cellref.hpp>
#include <components/to_utf8/to_utf8.hpp>

namespace ESM
{
    struct Cell;
    class ESMReader;
}

namespace MWRender
{
    // A placed object for distant rendering: model and transform, as in the cell reference.
    struct ObjectRef
    {
        uint32_t model = 0; // index into ObjectReader::modelPath
        float position[3] = { 0, 0, 0 };
        float rotation[3] = { 0, 0, 0 };
        float scale = 1.f;
        ESM::RefNum refNum; // objects disabled during the session are skipped by ObjectPaging
    };

    /*
        Reads the references of exterior cells with its own ESM readers (one per content file), the same way
        MWWorld::CellStore::loadRefs does: later plugins can change or delete a reference, moved references count in
        their new cell. Only references to records from the model list are kept.

        Cell records and their contexts are only read, so the reader needs no file headers. Not thread safe: one
        reader per thread. Strings are converted with the game's encoding, otherwise ids from non-English plugins
        would not match.
    */
    class ObjectReader
    {
    public:
        // The normal content files or the ones of groundcover=
        enum class Files
        {
            Content,
            Groundcover
        };

        // models: record id (lower case) -> model path; encoding: the plugins' encoding, as used by the game
        ObjectReader(const std::map<std::string, std::string>& models, ToUTF8::FromType encoding,
            Files files = Files::Content);
        ~ObjectReader();

        void read(const ESM::Cell& cell, std::vector<ObjectRef>& out);

        const std::string& modelPath(uint32_t index) const { return mModelPaths[index]; }
        size_t modelCount() const { return mModelPaths.size(); }

    private:
        const Files mFiles;
        std::unordered_map<std::string, uint32_t> mModels;
        std::vector<std::string> mModelPaths;
        std::unique_ptr<ToUTF8::Utf8Encoder> mEncoder; // must outlive the readers
        std::map<std::string, std::unique_ptr<ESM::ESMReader>> mReaders;
    };
}

#endif
