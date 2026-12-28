#include "custombones.hpp"

#include <algorithm>
#include <map>
#include <mutex>

#include <vsg/io/read.h>
#include <vsg/utils/SharedObjects.h>

#include <components/animation/clone.hpp>
#include <components/animation/transform.hpp>
#include <components/debug/debuglog.hpp>
#include <components/misc/resourcehelpers.hpp>
#include <components/misc/stringops.hpp>
#include <components/mwanimation/context.hpp>
#include <components/resource/resourcesystem.hpp>
#include <components/settings/settings.hpp>
#include <components/vfs/manager.hpp>
#include <components/vsgutil/name.hpp>
#include <components/vsgutil/resourcepath.hpp>
#include <components/vsgutil/traverse.hpp>

#include "../mwbase/environment.hpp"

#include "sheath.hpp"

namespace
{
    using BoneMap = std::map<std::string, Anim::Transform*>;

    // Adds the bones that the skeleton doesn't have. Each one goes below the bone with the name of its parent.
    class AddMissingBones : public vsgUtil::TConstTraverse<vsg::Node>
    {
    public:
        BoneMap& byName;

        AddMissingBones(BoneMap& bones)
            : byName(bones)
        {
            overrideMask = vsg::MASK_ALL;
        }

        using vsg::ConstVisitor::apply;
        void apply(const vsg::Transform& transform) override
        {
            auto bone = dynamic_cast<const Anim::Transform*>(&transform);
            if (!bone)
            {
                transform.traverse(*this);
                return;
            }
            const auto name = Misc::StringUtils::lowerCase(vsgUtil::getName(transform));
            Anim::Transform* current = nullptr;
            auto found = name.empty() ? byName.end() : byName.find(name);
            if (found != byName.end())
                current = found->second;
            else if (mParent)
            {
                auto copy = vsg::ref_ptr{ new Anim::Transform(*bone) };
                copy->children.clear();
                mParent->addChild(copy);
                if (!name.empty())
                    byName.emplace(name, copy.get());
                current = copy.get();
            }
            auto parent = mParent;
            mParent = current;
            transform.traverse(*this);
            mParent = parent;
        }

    private:
        Anim::Transform* mParent = nullptr;
    };

    // meshes/base_anim.nif -> animations/xbase_anim/
    std::string animationFolder(const std::string& model, const VFS::Manager& vfs)
    {
        std::string path
            = Misc::ResourceHelpers::correctActorModelPath(Misc::ResourceHelpers::withMeshesPrefix(model), &vfs);
        vfs.normalizeFilename(path);
        const size_t dot = path.find_last_of('.');
        if (dot == std::string::npos)
            return {};
        path.replace(dot, std::string::npos, "/");
        if (path.compare(0, 6, "meshes") == 0)
            path.replace(0, 6, "animations");
        return path;
    }
}

namespace MWRender
{
    std::vector<std::string> findAnimationFiles(
        const std::string& model, const std::string& extension, const VFS::Manager& vfs)
    {
        std::vector<std::string> files;
        const std::string folder = animationFolder(model, vfs);
        if (folder.empty())
            return files;
        const auto& index = vfs.getIndex();
        for (auto it = index.lower_bound(folder);
             it != index.end() && it->first.compare(0, folder.size(), folder) == 0; ++it)
        {
            const std::string& name = it->first;
            if (name.size() > extension.size()
                && name.compare(name.size() - extension.size(), extension.size(), extension) == 0)
                files.push_back(name);
        }
        return files;
    }

    bool useCustomBones()
    {
        static const bool additionalSources = Settings::Manager::getBool("use additional anim sources", "Game");
        return additionalSources || weaponSheathing() || shieldSheathing();
    }

    vsg::ref_ptr<vsg::Node> withCustomBones(vsg::ref_ptr<vsg::Node> model, const std::string& name,
        const std::vector<std::string>& skeletons, const MWAnim::Context& context)
    {
        const VFS::Manager& vfs = *MWBase::Environment::get().getResourceSystem()->getVFS();
        std::vector<std::string> files;
        for (const auto& skeleton : skeletons)
            for (auto& file : findAnimationFiles(skeleton, ".nif", vfs))
                if (std::find(files.begin(), files.end(), file) == files.end())
                    files.push_back(std::move(file));
        if (files.empty())
            return model;

        std::string key = name;
        for (const auto& file : files)
            key += "|" + file;
        static std::mutex mutex;
        // Never destroyed, because VSG objects must not be deleted after the static objects of VSG
        static auto& cache = *new std::map<std::string, vsg::ref_ptr<vsg::Node>>;
        std::lock_guard lock(mutex);
        if (auto found = cache.find(key); found != cache.end())
            return found->second;

        // The first one wins if a name is used more than once, same as in Anim::Bones
        BoneMap bones;
        Anim::CloneCallback nothing;
        Anim::PostCloneCallback collect
            = [&bones](const vsg::Node& original, const vsg::Node* clone) -> vsg::ref_ptr<vsg::Node> {
            if (auto bone = dynamic_cast<const Anim::Transform*>(clone))
            {
                const std::string& boneName = vsgUtil::getName(original);
                if (!boneName.empty())
                    bones.emplace(Misc::StringUtils::lowerCase(boneName), const_cast<Anim::Transform*>(bone));
            }
            return {};
        };
        Anim::cloneIfRequired(model, nothing, collect);

        // The usual options would add meshes/ to the path
        auto options = vsg::Options::create(*context.actorOptions);
        options->sharedObjects = vsg::SharedObjects::create();
        options->findFileCallback = [](const vsg::Path& file, const vsg::Options*) -> vsg::Path { return file; };
        for (const auto& file : files)
        {
            try
            {
                if (auto node = vsg::read_cast<vsg::Node>(vsgUtil::toPath(file), options))
                {
                    AddMissingBones visitor(bones);
                    node->accept(visitor);
                }
                else
                    Log(Debug::Warning) << "Warning: can not read the bones in " << file;
            }
            catch (std::exception& e)
            {
                Log(Debug::Error) << "Error: can not read the bones in " << file << ": " << e.what();
            }
        }
        cache[key] = model;
        return model;
    }
}
