#ifndef VSGOPENMW_MWANIMATION_CONTEXT_H
#define VSGOPENMW_MWANIMATION_CONTEXT_H

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <vsg/io/Options.h>
#include <vsg/core/ref_ptr.h>

#include <components/animation/mask.hpp>

namespace Anim
{
    class ControllerMap;
}
namespace vsgUtil
{
    class CompileContext;
}
namespace MWAnim
{
    struct ReadCache;
    std::shared_ptr<ReadCache> makeReadCache();

    /*
     * Configures scene graph creation.
     */
    struct Context
    {
        ~Context();

        struct Files
        {
            std::string wolfskin;
            std::string baseanim;
            std::string baseanimkna;
            std::string baseanimfemale;
            // The animations that all skeletons share
            std::string xbaseanim;
        } files;

        Files firstPersonFiles;

        std::string xargonianswimkna;

        const std::string& pickSkeleton(bool firstPerson, bool female, bool beast, bool werewolf) const;

        Anim::Mask mask{};

        vsg::ref_ptr<const vsg::Options> nodeOptions;
        vsg::ref_ptr<const vsg::Options> effectOptions;
        vsg::ref_ptr<const vsg::Options> actorOptions;
        vsg::ref_ptr<const vsg::Options> textureOptions;
        std::vector<vsg::ref_ptr<const vsg::Options>> partBoneOptions;
        vsg::ref_ptr<const vsg::Options> animOptions;

        // Finds more animations for a model. Empty if "use additional anim sources" is off.
        std::function<std::vector<std::string>(const std::string& model)> additionalAnimations;

        vsg::ref_ptr<vsgUtil::CompileContext> compileContext;

        vsg::ref_ptr<vsg::Node> readNode(const std::string& fname) const;
        vsg::ref_ptr<vsg::Node> readEffect(const std::string& fname) const;
        vsg::ref_ptr<vsg::Node> readActor(const std::string& fname) const;
        vsg::ref_ptr<vsg::Node> readPart(const std::string& fname, size_t partType) const;
        vsg::ref_ptr<Anim::ControllerMap> readAnimation(const std::string& file) const;
        std::vector<vsg::ref_ptr<Anim::ControllerMap>> readAnimations(const std::vector<std::string>& files) const;
        // Loads a model that will probably be needed soon. The options have to be the ones it gets read with later.
        void preload(const std::string& fname, const vsg::ref_ptr<const vsg::Options>& options) const;
        // Keeps a loaded model for another while, returns false if it has to be loaded first
        bool keepLoaded(const std::string& fname, const vsg::ref_ptr<const vsg::Options>& options) const;

        // Releases the models nobody has used for expiryDelay seconds. Meant to be called regularly from a worker
        // thread. Returns true if there were any.
        bool releaseUnused(double time, double expiryDelay) const;

        // Shared by copies of the context
        std::shared_ptr<ReadCache> readCache = makeReadCache();
    };
}

#endif
