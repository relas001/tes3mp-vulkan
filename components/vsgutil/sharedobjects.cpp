#include "sharedobjects.hpp"

#include <typeindex>
#include <unordered_set>
#include <vector>

namespace vsgUtil
{
    void SharedObjects::releaseUnused()
    {
        std::vector<vsg::ref_ptr<vsg::Object>> unused;
        // Objects refer to each other, so start again until nothing is left
        do
        {
            unused.clear();
            std::scoped_lock<std::recursive_mutex> lock(mutex);

            // Files can be shared objects as well, then both references are ours
            std::unordered_set<const vsg::Object*> files;
            auto& loadedObjects = _sharedObjects[std::type_index(typeid(vsg::LoadedObject))];
            for (auto it = loadedObjects.begin(); it != loadedObjects.end();)
            {
                // Another thread is just taking the model from here
                if ((*it)->referenceCount() > 1)
                {
                    ++it;
                    continue;
                }
                const auto& object = static_cast<const vsg::LoadedObject&>(**it).object;
                if (!object || object->referenceCount() == 1)
                {
                    unused.push_back(*it);
                    it = loadedObjects.erase(it);
                    continue;
                }
                if (object->referenceCount() == 2)
                    files.insert(object.get());
                ++it;
            }

            for (auto& [type, objects] : _sharedObjects)
            {
                if (&objects == &loadedObjects)
                    continue;
                for (auto it = objects.begin(); it != objects.end();)
                {
                    const auto references = (*it)->referenceCount();
                    if (references == 1 || (references == 2 && files.count(it->get())))
                    {
                        unused.push_back(*it);
                        it = objects.erase(it);
                    }
                    else
                        ++it;
                }
            }
        } while (!unused.empty());
    }

    void releaseUnused(const vsg::ref_ptr<const vsg::Options>& options)
    {
        if (!options)
            return;
        if (auto* sharedObjects = dynamic_cast<SharedObjects*>(options->sharedObjects.get()))
            sharedObjects->releaseUnused();
    }
}
