#include "context.hpp"

#include <algorithm>
#include <condition_variable>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <stdexcept>
#include <string_view>

#include <vsg/io/read.h>
#include <vsg/utils/FindDynamicObjects.h>
#include <vsg/utils/PropagateDynamicObjects.h>
#include <vsg/utils/SharedObjects.h>

#include <components/animation/controllermap.hpp>
#include <components/vsgutil/compilecontext.hpp>
#include <components/vsgutil/resourcepath.hpp>
#include <components/vsgutil/sharedobjects.hpp>

namespace MWAnim
{
    // Looking up a model in VSG's cache means building and comparing a key with a copy of all options, which takes too long
    // when a cell with hundreds of objects is loaded. This keeps the models that are in VSG's cache as well, so vsg::read
    // would return the same object. release() has to be called before that cache is cleaned.
    //
    // The references are strong on purpose, creating an observer_ptr is not thread safe.
    struct ReadCache
    {
        struct Key
        {
            const vsg::Options* options;
            std::string path;
        };
        struct KeyView
        {
            const vsg::Options* options;
            std::string_view path;
        };
        struct Less
        {
            using is_transparent = void;
            template <class A, class B>
            bool operator()(const A& a, const B& b) const
            {
                if (a.options != b.options)
                    return std::less<const vsg::Options*>()(a.options, b.options);
                return std::string_view(a.path) < std::string_view(b.path);
            }
        };
        struct Entry
        {
            vsg::ref_ptr<const vsg::Options> options; // keeps the address in the key valid
            vsg::ref_ptr<vsg::Object> object;
            double lastUsed = -1.0; // not checked yet
        };

        std::mutex mutex;
        std::map<Key, Entry, Less> entries;
        std::set<Key, Less> loading;
        std::condition_variable loaded;

        vsg::ref_ptr<vsg::Object> read(const std::string& path, const vsg::ref_ptr<const vsg::Options>& options)
        {
            if (!options || !options->sharedObjects
                || (options->findDynamicObjects && options->propagateDynamicObjects))
                return vsg::read(vsgUtil::toPath(path), options);
            {
                std::unique_lock lock(mutex);
                while (true)
                {
                    auto found = entries.find(KeyView{ options.get(), path });
                    if (found != entries.end())
                        return found->second.object;
                    if (loading.insert(Key{ options.get(), path }).second)
                        break;
                    loaded.wait(lock); // another thread is loading it
                }
            }
            struct Loading
            {
                ReadCache& cache;
                Key key;
                ~Loading()
                {
                    {
                        std::lock_guard lock(cache.mutex);
                        cache.loading.erase(key);
                    }
                    cache.loaded.notify_all();
                }
            } guard{ *this, Key{ options.get(), path } };
            const vsg::Path file = vsgUtil::toPath(path);
            auto object = vsg::read(file, options);
            // Only keep it if VSG caches it too. Missing files are kept as well, or every attempt would search for them
            // again.
            if (options->sharedObjects->suitable(file) && options->sharedObjects->contains(file, options)
                && vsg::read(file, options) == object)
            {
                std::lock_guard lock(mutex);
                auto& entry = entries[Key{ options.get(), path }];
                entry.options = options;
                entry.object = object;
            }
            return object;
        }

        bool keep(const std::string& path, const vsg::Options* options)
        {
            std::lock_guard lock(mutex);
            auto found = entries.find(KeyView{ options, path });
            if (found == entries.end())
                return false;
            found->second.lastUsed = -1.0;
            return true;
        }

        // Drops the models that nobody but the two caches has used for a while, returns true if there were any
        bool release(double time, double expiryDelay)
        {
            std::vector<Entry> released; // destroyed after the lock is gone
            std::lock_guard lock(mutex);
            for (auto it = entries.begin(); it != entries.end();)
            {
                Entry& entry = it->second;
                // The animations stay, all actors share a few files
                if (entry.lastUsed < 0.0 || (entry.object && entry.object->referenceCount() > 2)
                    || dynamic_cast<const Anim::ControllerMap*>(entry.object.get()))
                    entry.lastUsed = time;
                if (time - entry.lastUsed >= expiryDelay)
                {
                    released.push_back(std::move(entry));
                    it = entries.erase(it);
                }
                else
                    ++it;
            }
            return !released.empty();
        }
    };

    std::shared_ptr<ReadCache> makeReadCache()
    {
        return std::make_shared<ReadCache>();
    }

    namespace
    {
        template <class T>
        vsg::ref_ptr<T> readAs(
            const Context& ctx, const std::string& path, const vsg::ref_ptr<const vsg::Options>& options)
        {
            auto object = ctx.readCache->read(path, options);
            // ref_ptr::cast would return null for classes that don't use vsg::Inherit, such as Anim::ControllerMap
            return vsg::ref_ptr<T>(dynamic_cast<T*>(object.get()));
        }

        vsg::ref_ptr<vsg::Node> readNodeOrThrow(
            const Context& ctx, const std::string& path, const vsg::ref_ptr<const vsg::Options>& options)
        {
            if (auto node = readAs<vsg::Node>(ctx, path, options))
                return node;
            throw std::runtime_error("!readNode(\"" + path + "\")");
        }
    }

    Context::~Context() {}

    const std::string& Context::pickSkeleton(bool firstPerson, bool isFemale, bool isBeast, bool isWerewolf) const
    {
        auto& f = firstPerson ? firstPersonFiles : files;
        if (isWerewolf)
            return f.wolfskin;
        else if (isBeast)
            return f.baseanimkna;
        else if (isFemale)
            return f.baseanimfemale;
        else
            return f.baseanim;
    }

    vsg::ref_ptr<vsg::Node> Context::readEffect(const std::string& fname) const
    {
        return readNodeOrThrow(*this, fname, effectOptions);
    }

    vsg::ref_ptr<vsg::Node> Context::readNode(const std::string& fname) const
    {
        return readNodeOrThrow(*this, fname, nodeOptions);
    }

    vsg::ref_ptr<vsg::Node> Context::readActor(const std::string& fname) const
    {
        return readNodeOrThrow(*this, fname, actorOptions);
    }

    vsg::ref_ptr<vsg::Node> Context::readPart(const std::string& fname, size_t partType) const
    {
        return readNodeOrThrow(*this, fname, partBoneOptions[partType]);
    }

    vsg::ref_ptr<Anim::ControllerMap> Context::readAnimation(const std::string& file) const
    {
        return readAs<Anim::ControllerMap>(*this, file, animOptions);
    }

    std::vector<vsg::ref_ptr<Anim::ControllerMap>> Context::readAnimations(const std::vector<std::string>& files) const
    {
        std::vector<vsg::ref_ptr<Anim::ControllerMap>> ret;
        for (auto& file : files)
        {
            if (auto anim = readAnimation(file))
                ret.emplace_back(anim);
            if (!additionalAnimations)
                continue;
            for (auto& additional : additionalAnimations(file))
                if (auto anim = readAnimation(additional))
                    ret.emplace_back(anim);
        }
        return ret;
    }

    void Context::preload(const std::string& fname, const vsg::ref_ptr<const vsg::Options>& options) const
    {
        try
        {
            auto node = readCache->read(fname, options).cast<vsg::Node>();
            if (node)
                compileContext->compile(node);
        }
        catch (const std::exception&)
        {
            // The error is shown when the model is needed
        }
    }

    bool Context::keepLoaded(const std::string& fname, const vsg::ref_ptr<const vsg::Options>& options) const
    {
        return readCache->keep(fname, options.get());
    }

    bool Context::releaseUnused(double time, double expiryDelay) const
    {
        // The frames in flight may still use what has just left the scene
        if (!readCache->release(time, std::max(expiryDelay, 1.0)))
            return false;
        for (auto& options : partBoneOptions)
            vsgUtil::releaseUnused(options);
        vsgUtil::releaseUnused(nodeOptions);
        vsgUtil::releaseUnused(effectOptions);
        vsgUtil::releaseUnused(actorOptions);
        vsgUtil::releaseUnused(textureOptions);
        return true;
    }
}
