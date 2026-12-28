#include "objectreader.hpp"

#include <algorithm>
#include <iostream>

#include <components/esm/esmreader.hpp>
#include <components/esm/loadcell.hpp>
#include <components/misc/stringops.hpp>

namespace MWRender
{
    ObjectReader::ObjectReader(
        const std::map<std::string, std::string>& models, ToUTF8::FromType encoding, Files files)
        : mFiles(files)
        , mEncoder(std::make_unique<ToUTF8::Utf8Encoder>(encoding))
    {
        std::unordered_map<std::string, uint32_t> paths;
        for (const auto& [id, model] : models)
        {
            auto [it, inserted] = paths.try_emplace(model, static_cast<uint32_t>(mModelPaths.size()));
            if (inserted)
                mModelPaths.push_back(model);
            mModels.emplace(id, it->second);
        }
    }

    ObjectReader::~ObjectReader() = default;

    void ObjectReader::read(const ESM::Cell& cell, std::vector<ObjectRef>& out)
    {
        // Like CellStore::loadRef: a reference with the same number in a later plugin replaces the earlier one
        struct Entry
        {
            bool object = false;
            bool deleted = false;
            ObjectRef ref;
        };
        std::map<ESM::RefNum, Entry> refs;
        auto apply = [&](const ESM::CellRef& ref, bool deleted) {
            if (ref.mRefNum.fromGroundcoverFile() != (mFiles == Files::Groundcover))
                return;
            Entry entry;
            entry.deleted = deleted;
            auto found = mModels.find(Misc::StringUtils::lowerCase(ref.mRefID));
            if (found != mModels.end())
            {
                entry.object = true;
                entry.ref.model = found->second;
                for (int i = 0; i < 3; ++i)
                {
                    entry.ref.position[i] = ref.mPos.pos[i];
                    entry.ref.rotation[i] = ref.mPos.rot[i];
                }
                entry.ref.scale = ref.mScale;
                entry.ref.refNum = ref.mRefNum;
            }
            refs[ref.mRefNum] = entry;
        };

        for (size_t i = 0; i < cell.mContextList.size(); ++i)
        {
            if (mFiles == Files::Groundcover && cell.mContextList[i].index < ESM::GroundcoverIndex)
                continue;
            auto& reader = mReaders[cell.mContextList[i].filename];
            if (!reader)
            {
                reader = std::make_unique<ESM::ESMReader>();
                reader->setEncoder(mEncoder.get());
            }
            try
            {
                cell.restore(*reader, static_cast<int>(i));
                ESM::CellRef ref;
                ref.mRefNum.mContentFile = ESM::RefNum::RefNum_NoContentFile;
                bool deleted = false;
                while (ESM::Cell::getNextRef(*reader, ref, deleted))
                {
                    // moved references are picked up by the cell they moved to (its mLeasedRefs)
                    if (std::find(cell.mMovedRefs.begin(), cell.mMovedRefs.end(), ref.mRefNum) != cell.mMovedRefs.end())
                        continue;
                    apply(ref, deleted);
                }
            }
            catch (const std::exception& e)
            {
                std::cerr << "Object paging: references of cell " << cell.getGridX() << "," << cell.getGridY() << ": "
                          << e.what() << std::endl;
            }
        }
        for (const auto& [ref, deleted] : cell.mLeasedRefs)
            apply(ref, deleted);

        for (const auto& [num, entry] : refs)
        {
            if (entry.object && !entry.deleted)
                out.push_back(entry.ref);
        }
    }
}
