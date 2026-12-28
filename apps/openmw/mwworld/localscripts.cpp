#include "localscripts.hpp"

#include <components/debug/debuglog.hpp>
#include <components/misc/prefetch.hpp>

#include "esmstore.hpp"
#include "cellstore.hpp"
#include "class.hpp"
#include "containerstore.hpp"

namespace
{

    struct AddScriptsVisitor
    {
        AddScriptsVisitor(MWWorld::LocalScripts& scripts)
            : mScripts(scripts)
        {
        }
        MWWorld::LocalScripts& mScripts;

        bool operator()(const MWWorld::Ptr& ptr)
        {
            if (ptr.getRefData().isDeleted())
                return true;

            std::string script = ptr.getClass().getScript(ptr);

            if (!script.empty())
                mScripts.add(script, ptr);

            return true;
        }
    };

    struct AddContainerItemScriptsVisitor
    {
        AddContainerItemScriptsVisitor(MWWorld::LocalScripts& scripts)
            : mScripts(scripts)
        {
        }
        MWWorld::LocalScripts& mScripts;

        bool operator()(const MWWorld::Ptr& containerPtr)
        {
            // Ignore containers without generated content
            if (containerPtr.getTypeName() == typeid(ESM::Container).name() &&
                containerPtr.getRefData().getCustomData() == nullptr)
                return true;

            MWWorld::ContainerStore& container = containerPtr.getClass().getContainerStore(containerPtr);
            for(MWWorld::ContainerStoreIterator it = container.begin(); it != container.end(); ++it)
            {
                std::string script = it->getClass().getScript(*it);
                if(script != "")
                {
                    MWWorld::Ptr item = *it;
                    item.mCell = containerPtr.getCell();
                    mScripts.add (script, item);
                }
            }
            return true;
        }
    };

}

MWWorld::LocalScripts::LocalScripts (const MWWorld::ESMStore& store) : mStore (store)
{
}

void MWWorld::LocalScripts::startIteration()
{
    std::erase_if(mScripts, [] (const Entry& entry) { return !entry.mScript; });
    mNext = mScripts.empty() ? sEnd : 0;
}

void MWWorld::LocalScripts::skipRemoved()
{
    while (mNext < mScripts.size() && !mScripts[mNext].mScript)
        ++mNext;
    if (mNext >= mScripts.size())
        mNext = sEnd;
}

bool MWWorld::LocalScripts::getNext(Script*& script, Ptr& ptr)
{
    if (mNext == sEnd)
        return false;

    script = mScripts[mNext].mScript;
    ptr = mScripts[mNext].mPtr;

    // The objects of the next scripts are rarely in the cache
    if (mNext + 4 < mScripts.size() && mScripts[mNext + 4].mScript)
        Misc::prefetch(&mScripts[mNext + 4].mPtr.mRef->mData, sizeof(RefData));
    if (mNext + 2 < mScripts.size() && mScripts[mNext + 2].mScript)
    {
        const MWScript::Locals& locals = mScripts[mNext + 2].mPtr.mRef->mData.getLocals();
        Misc::prefetch(locals.mShorts.data());
        Misc::prefetch(locals.mFloats.data());
    }

    ++mNext;
    skipRemoved();
    return true;
}

void MWWorld::LocalScripts::add (const std::string& scriptName, const Ptr& ptr)
{
    if (const ESM::Script *script = mStore.get<ESM::Script>().search (scriptName))
    {
        try
        {
            ptr.getRefData().setLocals (*script);

            for (const Entry& entry : mScripts)
                if (entry.mScript && entry.mPtr==ptr)
                {
                    Log(Debug::Warning) << "Error: tried to add local script twice for " << ptr.getCellRef().getRefId();
                    remove(ptr);
                    break;
                }

            mScripts.push_back ({ &*mNames.try_emplace (scriptName).first, ptr });
        }
        catch (const std::exception& exception)
        {
            Log(Debug::Error)
                << "failed to add local script " << scriptName
                << " because an exception has been thrown: " << exception.what();
        }
    }
    else
        Log(Debug::Warning)
            << "failed to add local script " << scriptName
            << " because the script does not exist.";
}

void MWWorld::LocalScripts::addCell (CellStore *cell)
{
    AddScriptsVisitor addScriptsVisitor(*this);
    cell->forEach(addScriptsVisitor);

    AddContainerItemScriptsVisitor addContainerItemScriptsVisitor(*this);
    cell->forEachType<ESM::NPC>(addContainerItemScriptsVisitor);
    cell->forEachType<ESM::Creature>(addContainerItemScriptsVisitor);
    cell->forEachType<ESM::Container>(addContainerItemScriptsVisitor);
}

void MWWorld::LocalScripts::clear()
{
    mScripts.clear();
    mNext = sEnd;
}

void MWWorld::LocalScripts::clearCell (CellStore *cell)
{
    for (std::size_t i = 0; i < mScripts.size(); ++i)
        if (mScripts[i].mScript && mScripts[i].mPtr.mCell==cell)
            remove (i);
}

void MWWorld::LocalScripts::remove (std::size_t index)
{
    mScripts[index].mScript = nullptr;
    if (index == mNext)
        skipRemoved();
}

void MWWorld::LocalScripts::remove (RefData *ref)
{
    for (std::size_t i = 0; i < mScripts.size(); ++i)
        if (mScripts[i].mScript && &(mScripts[i].mPtr.getRefData()) == ref)
        {
            remove (i);
            break;
        }
}

void MWWorld::LocalScripts::remove (const Ptr& ptr)
{
    for (std::size_t i = 0; i < mScripts.size(); ++i)
        if (mScripts[i].mScript && mScripts[i].mPtr==ptr)
        {
            remove (i);
            break;
        }
}
