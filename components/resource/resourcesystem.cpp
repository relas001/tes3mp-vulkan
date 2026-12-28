#include "resourcesystem.hpp"

#include <algorithm>

#include <vsg/io/Options.h>
#include <vsg/io/glsl.h>
#include <vsg/nodes/Node.h>
#include <vsg/state/Sampler.h>
#include <vsg/utils/FindDynamicObjects.h>
#include <vsg/utils/PropagateDynamicObjects.h>

#include <vsgXchange/images.h>

#include <components/misc/resourcehelpers.hpp>
#include <components/nif/niffile.hpp>
#include <components/pipeline/builder.hpp>
#include <components/settings/settings.hpp>
#include <components/vfs/manager.hpp>
#include <components/vsgadapters/images.hpp>
#include <components/vsgadapters/nif/kf.hpp>
#include <components/vsgadapters/nif/nif.hpp>
#include <components/vsgadapters/vfs.hpp>
#include <components/vsgutil/resourcepath.hpp>
#include <components/vsgutil/sharedobjects.hpp>

#include "decompress.hpp"
#include "fallback.hpp"
#include "imagemanager.hpp"
#include "niffilemanager.hpp"
#include "scenemanager.hpp"
#include "shadersettings.hpp"

namespace
{
    vsg::ref_ptr<const vsg::Options> createShaderOptions(const std::string& shaderPath)
    {
        auto options = vsg::Options::create();
        auto shaderSettings = vsg::ref_ptr{ new Resource::ShaderSettings };
        options->paths = { shaderPath };
        options->readerWriters = { shaderSettings, vsg::glsl::create() };
        options->sharedObjects = vsgUtil::SharedObjects::create();
        return options;
    }

    vsg::ref_ptr<const vsg::Options> createImageOptions(const VFS::Manager* vfs, bool decompress)
    {
        auto options = vsg::Options::create();
        vsg::ReaderWriters children
            = { vsg::ref_ptr{ new vsgAdapters::images(vsgXchange::images::create()->readerWriters) } };
        if (decompress)
        {
            auto wrapper = vsg::ref_ptr{ new Resource::Decompress() };
            wrapper->readerWriters = children;
            children = { wrapper };
        }

        // Nothing is shared, the interface releases the pixels of its images after the upload
        options->readerWriters = { vsg::ref_ptr{ new vsgAdapters::vfs(*vfs, children) } };
        return options;
    }

    vsg::ref_ptr<const vsg::Options> createTextureOptions(const VFS::Manager* vfs, const vsg::Options& imageOptions)
    {
        auto textureOptions = vsg::Options::create(imageOptions);
        textureOptions->paths = { "textures" };
        textureOptions->sharedObjects = vsgUtil::SharedObjects::create();
        textureOptions->findFileCallback = [vfs](const vsg::Path& file, const vsg::Options* options) -> vsg::Path {
            for (auto& dir : options->paths)
            {
                const vsg::Path corrected = vsgUtil::toPath(
                    Misc::ResourceHelpers::correctResourcePath(dir.string(), vsgUtil::toName(file), vfs));
                if (corrected != file)
                    return corrected;
            }
            return file;
        };
        auto fallback = vsg::ref_ptr{ new Resource::Fallback };
        fallback->fallbackObject = vsg::ubvec4Array2D::create(
            1, 1, vsg::ubvec4(0xff, 0x00, 0xff, 0xff), vsg::Data::Properties{ VK_FORMAT_R8G8B8A8_UNORM });
        textureOptions->readerWriters.push_back(fallback);
        return textureOptions;
    }

    vsg::ref_ptr<const vsg::Options> createNodeOptions(const VFS::Manager* vfs, const Pipeline::Builder& builder,
        vsg::ref_ptr<const vsg::Options> textureOptions, int computeBin, int depthSortedBin)
    {
        auto nodeOptions = vsg::Options::create();
        nodeOptions->sharedObjects = vsgUtil::SharedObjects::create();
        // Models are cloned by MWAnim::cloneIfRequired. The copy VSG makes on reading would lose nodes that have no
        // clone() of their own, for example the compute commands of particle systems.
        nodeOptions->findDynamicObjects = {};
        nodeOptions->propagateDynamicObjects = {};
        nodeOptions->findFileCallback = [](const vsg::Path& file, const vsg::Options* options) -> vsg::Path
        {
            return vsgUtil::toPath(Misc::ResourceHelpers::withMeshesPrefix(vsgUtil::toName(file)));
        };

        auto fallback = vsg::ref_ptr{ new Resource::Fallback };
        static const char* const sMeshTypes[] = { "nif", "osg", "osgt", "osgb", "osgx", "osg2", "dae" };
        for (unsigned int i = 0; i < sizeof(sMeshTypes) / sizeof(sMeshTypes[0]); ++i)
            fallback->fallbackFiles.push_back("marker_error." + std::string(sMeshTypes[i]));
        fallback->fallbackObject = vsg::Node::create();

        auto vfsReader = vsg::ref_ptr{ new vsgAdapters::vfs(*vfs) };
        const bool loadUnsupportedFiles = Settings::Manager::getBool("load unsupported nif files", "Models");
        vsgAdapters::nif::setLoadUnsupportedFiles(loadUnsupportedFiles); // models and animations
        Nif::NIFFile::setLoadUnsupportedFiles(loadUnsupportedFiles); // collision shapes
        vsgAdapters::nif::AutoMaps autoMaps;
        autoMaps.vfs = vfs;
        autoMaps.exists = [vfs](const std::string& path) { return vfs->exists(path); };
        autoMaps.normalMaps = Settings::Manager::getBool("auto use object normal maps", "Shaders");
        autoMaps.specularMaps = Settings::Manager::getBool("auto use object specular maps", "Shaders");
        autoMaps.normalPattern = Settings::Manager::getString("normal map pattern", "Shaders");
        autoMaps.normalHeightPattern = Settings::Manager::getString("normal height map pattern", "Shaders");
        autoMaps.specularPattern = Settings::Manager::getString("specular map pattern", "Shaders");
        vfsReader->add(
            vsg::ref_ptr{ new vsgAdapters::nif(builder, textureOptions, computeBin, depthSortedBin, autoMaps) });

        nodeOptions->readerWriters = { vfsReader, fallback };
        return nodeOptions;
    }

    vsg::ref_ptr<const vsg::Options> createAnimationOptions(const VFS::Manager* vfs)
    {
        auto vfsReader = vsg::ref_ptr{ new vsgAdapters::vfs(*vfs, { vsg::ref_ptr{ new vsgAdapters::kf } }) };
        auto options = vsg::Options::create();
        options->findFileCallback = [vfs](const vsg::Path& in_file, const vsg::Options* options) -> vsg::Path {
            // The files in animations/ already have their full name
            if (vsg::lowerCaseFileExtension(in_file) == ".kf")
                return in_file;
            auto file = Misc::ResourceHelpers::correctActorModelPath(
                Misc::ResourceHelpers::withMeshesPrefix(vsgUtil::toName(in_file)), vfs);
            const size_t dot = file.find_last_of('.');
            if (dot == std::string::npos)
                return {};
            file.replace(dot, std::string::npos, ".kf");
            if (!vfs->exists(file))
                return {};
            return vsgUtil::toPath(file);
        };
        options->readerWriters = { vfsReader };
        options->sharedObjects = vsgUtil::SharedObjects::create();
        return options;
    }
}

namespace Resource
{

    ResourceSystem::ResourceSystem(const VFS::Manager *vfs)
        : mVFS(vfs)
    {
        mNifFileManager.reset(new NifFileManager(vfs));
        mImageManager.reset(new ImageManager(vfs));
        mSceneManager.reset(new SceneManager(vfs, mImageManager.get(), mNifFileManager.get()));

        addResourceManager(mNifFileManager.get());
        // note, scene references images so add images afterwards for correct implementation of updateCache()
        addResourceManager(mSceneManager.get());
        addResourceManager(mImageManager.get());
    }

    ResourceSystem::~ResourceSystem()
    {
        // this has to be defined in the .cpp file as we can't delete incomplete types

        mResourceManagers.clear();
    }

    SceneManager* ResourceSystem::getSceneManager()
    {
        return mSceneManager.get();
    }

    ImageManager* ResourceSystem::getImageManager()
    {
        return mImageManager.get();
    }

    NifFileManager* ResourceSystem::getNifFileManager()
    {
        return mNifFileManager.get();
    }

    void ResourceSystem::setExpiryDelay(double expiryDelay)
    {
        mExpiryDelay = expiryDelay;
        for (std::vector<BaseResourceManager*>::iterator it = mResourceManagers.begin(); it != mResourceManagers.end(); ++it)
            (*it)->setExpiryDelay(expiryDelay);

        // NIF files aren't needed any more once the converted objects are cached in SceneManager / BulletShapeManager,
        // so no point in using an expiry delay
        mNifFileManager->setExpiryDelay(0.0);
    }

    void ResourceSystem::updateCache(double referenceTime)
    {
        for (std::vector<BaseResourceManager*>::iterator it = mResourceManagers.begin(); it != mResourceManagers.end(); ++it)
            (*it)->updateCache(referenceTime);
    }

    void ResourceSystem::clearCache()
    {
        for (std::vector<BaseResourceManager*>::iterator it = mResourceManagers.begin(); it != mResourceManagers.end(); ++it)
            (*it)->clearCache();
    }

    void ResourceSystem::addResourceManager(BaseResourceManager *resourceMgr)
    {
        mResourceManagers.push_back(resourceMgr);
    }

    void ResourceSystem::removeResourceManager(BaseResourceManager *resourceMgr)
    {
        std::vector<BaseResourceManager*>::iterator found = std::find(mResourceManagers.begin(), mResourceManagers.end(), resourceMgr);
        if (found != mResourceManagers.end())
            mResourceManagers.erase(found);
    }

    const VFS::Manager* ResourceSystem::getVFS() const
    {
        return mVFS;
    }

    void ResourceSystem::reportStats(unsigned int frameNumber, osg::Stats *stats) const
    {
        for (std::vector<BaseResourceManager*>::const_iterator it = mResourceManagers.begin(); it != mResourceManagers.end(); ++it)
            (*it)->reportStats(frameNumber, stats);
    }

    void ResourceSystem::releaseGLObjects(osg::State *state)
    {
        for (std::vector<BaseResourceManager*>::const_iterator it = mResourceManagers.begin(); it != mResourceManagers.end(); ++it)
            (*it)->releaseGLObjects(state);
    }

    void ResourceSystem::initVulkan(const std::string& shaderPath, vsg::ref_ptr<vsg::Sampler> defaultSampler,
        bool supportsCompressedImages, int computeBin, int depthSortedBin)
    {
        shaderOptions = createShaderOptions(shaderPath);
        builder = std::make_unique<const Pipeline::Builder>(shaderOptions, defaultSampler);
        imageOptions = createImageOptions(mVFS, !supportsCompressedImages);
        textureOptions = createTextureOptions(mVFS, *imageOptions);

        auto modelTextures = vsg::Options::create(*textureOptions);
        modelTextures->sharedObjects = vsgUtil::SharedObjects::create();
        modelTextureOptions = modelTextures;

        nodeOptions = createNodeOptions(mVFS, *builder, modelTextureOptions, computeBin, depthSortedBin);
        animationOptions = createAnimationOptions(mVFS);
    }

}
