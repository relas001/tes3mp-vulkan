#include "animcontext.hpp"

#include <components/animation/mask.hpp>
#include <components/misc/resourcehelpers.hpp>
#include <components/mwanimation/partbones.hpp>
#include <components/pipeline/override.hpp>
#include <components/pipeline/material.hpp>
#include <components/resource/resourcesystem.hpp>
#include <components/settings/settings.hpp>
#include <components/vfs/manager.hpp>
#include <components/vsgutil/resourcepath.hpp>
#include <components/vsgutil/sharedobjects.hpp>

#include "custombones.hpp"
#include "mask.hpp"

namespace
{
    vsg::ref_ptr<vsg::Options> actorOptions(Resource::ResourceSystem* resourceSystem)
    {
        auto options = vsg::Options::create(*resourceSystem->nodeOptions);
        options->sharedObjects = vsgUtil::SharedObjects::create();
        options->findFileCallback = [resourceSystem](const vsg::Path& file, const vsg::Options* options) -> vsg::Path
        {
            std::string path = Misc::ResourceHelpers::withMeshesPrefix(vsgUtil::toName(file));
            return vsgUtil::toPath(Misc::ResourceHelpers::correctActorModelPath(path, resourceSystem->getVFS()));
        };
        return options;
    }

    vsg::ref_ptr<vsg::Options> effectOptions(const vsg::Options& base)
    {
        auto options = vsg::Options::create(base);
        options->sharedObjects = vsgUtil::SharedObjects::create();
        // Effects are lit like any other object, as in 0.47. The extra white ambient light only appeared in 0.48.
        return options;
    }

    std::vector<vsg::ref_ptr<const vsg::Options>> partBoneOptions(const vsg::Options& base)
    {
        std::vector<vsg::ref_ptr<const vsg::Options>> ret(ESM::PRT_Count);
        for (int i = 0; i < ESM::PRT_Count; ++i)
        {
            auto options = vsg::Options::create(base);
            options->sharedObjects = vsgUtil::SharedObjects::create();
            auto& bonename = MWAnim::sPartBones.at(static_cast<ESM::PartReferenceType>(i));
            if (bonename.find("Left") != std::string::npos)
            {
                auto override_ = vsg::ref_ptr{ new Pipeline::Override };
                override_->pipelineOptions = [](Pipeline::Options& o) {
                    if (!o.shader.hasMode(Pipeline::Mode::SKIN))
                        o.frontFace = VK_FRONT_FACE_CLOCKWISE;
                };
                override_->composite(*options);
            }
            // PRT_Hair seems to be the only type that breaks consistency and uses a filter that's different from the
            // attachment bone
            options->setValue("skinfilter", (i == ESM::PRT_Hair) ? "hair" : bonename);
            ret[i] = options;
        }
        return ret;
    }
}
namespace MWRender
{
    MWAnim::Context animContext(Resource::ResourceSystem* resourceSystem, vsg::ref_ptr<vsgUtil::CompileContext> in_compile,
        const vsg::Options* baseNodeOptions)
    {
        if (!baseNodeOptions)
            baseNodeOptions = resourceSystem->nodeOptions;
        const VFS::Manager* vfs = resourceSystem->getVFS();
        // NifVsg::canOptimize needs the full path. It looks at the name after the last slash to find the files that
        // must keep all their bones.
        auto model = [vfs](const char* setting) {
            return Misc::ResourceHelpers::correctActorModelPath(Settings::Manager::getString(setting, "Models"), vfs);
        };
        std::function<std::vector<std::string>(const std::string&)> additionalAnimations;
        if (Settings::Manager::getBool("use additional anim sources", "Game"))
            additionalAnimations = [vfs](const std::string& file) { return findAnimationFiles(file, ".kf", *vfs); };
        return { .files = { .wolfskin = model("wolfskin"),
                     .baseanim = model("baseanim"),
                     .baseanimkna = model("baseanimkna"),
                     .baseanimfemale = model("baseanimfemale"),
                     .xbaseanim = model("xbaseanim") },
            .firstPersonFiles = { .wolfskin = model("wolfskin1st"),
                .baseanim = model("xbaseanim1st"),
                .baseanimkna = model("baseanimkna1st"),
                .baseanimfemale = model("baseanimfemale1st"),
                .xbaseanim = model("xbaseanim1st") },
            .xargonianswimkna = model("xargonianswimkna"),
            .mask = { Mask_Particle },
            .nodeOptions = vsg::ref_ptr{ baseNodeOptions },
            .effectOptions = effectOptions(*baseNodeOptions),
            .actorOptions = actorOptions(resourceSystem),
            .textureOptions = resourceSystem->textureOptions,
            .partBoneOptions = partBoneOptions(*baseNodeOptions),
            .animOptions = resourceSystem->animationOptions,
            .additionalAnimations = additionalAnimations,
            .compileContext = in_compile };
    }
}
