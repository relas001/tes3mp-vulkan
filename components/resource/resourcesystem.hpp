#ifndef OPENMW_COMPONENTS_RESOURCE_RESOURCESYSTEM_H
#define OPENMW_COMPONENTS_RESOURCE_RESOURCESYSTEM_H

#include <vsg/core/ref_ptr.h>

#include <memory>
#include <string>
#include <vector>

namespace vsg
{
    class Options;
    class Sampler;
}

namespace Pipeline
{
    class Builder;
}

namespace VFS
{
    class Manager;
}

namespace osg
{
    class Stats;
    class State;
}

namespace Resource
{

    class SceneManager;
    class ImageManager;
    class NifFileManager;
    class BaseResourceManager;

    /// @brief Wrapper class that constructs and provides access to the most commonly used resource subsystems.
    /// @par Resource subsystems can be used with multiple OpenGL contexts, just like the OSG equivalents, but
    ///     are built around the use of a single virtual file system.
    class ResourceSystem
    {
    public:
        ResourceSystem(const VFS::Manager* vfs);
        ~ResourceSystem();

        /// Set up the Vulkan loaders, the members below are empty until then
        void initVulkan(const std::string& shaderPath, vsg::ref_ptr<vsg::Sampler> defaultSampler,
            bool supportsCompressedImages, int computeBin, int depthSortedBin);

        vsg::ref_ptr<const vsg::Options> shaderOptions;
        std::unique_ptr<const Pipeline::Builder> builder;
        vsg::ref_ptr<const vsg::Options> imageOptions;
        vsg::ref_ptr<const vsg::Options> textureOptions;
        // Model textures drop their pixels after the upload to the GPU, so they have a read cache of their own.
        // See vsgUtil::sharedTextureDescriptorImage.
        vsg::ref_ptr<const vsg::Options> modelTextureOptions;
        vsg::ref_ptr<const vsg::Options> nodeOptions;
        vsg::ref_ptr<const vsg::Options> animationOptions;

        SceneManager* getSceneManager();
        ImageManager* getImageManager();
        NifFileManager* getNifFileManager();

        /// Indicates to each resource manager to clear the cache, i.e. to drop cached objects that are no longer referenced.
        /// @note May be called from any thread if you do not add or remove resource managers at that point.
        void updateCache(double referenceTime);

        /// Indicates to each resource manager to clear the entire cache.
        /// @note May be called from any thread if you do not add or remove resource managers at that point.
        void clearCache();

        /// Add this ResourceManager to be handled by the ResourceSystem.
        /// @note Does not transfer ownership.
        void addResourceManager(BaseResourceManager* resourceMgr);
        /// @note Do nothing if resourceMgr does not exist.
        /// @note Does not delete resourceMgr.
        void removeResourceManager(BaseResourceManager* resourceMgr);

        /// How long to keep objects in cache after no longer being referenced.
        void setExpiryDelay(double expiryDelay);
        double getExpiryDelay() const { return mExpiryDelay; }

        /// @note May be called from any thread.
        const VFS::Manager* getVFS() const;

        void reportStats(unsigned int frameNumber, osg::Stats* stats) const;

        /// Call releaseGLObjects for each resource manager.
        void releaseGLObjects(osg::State* state);

    private:
        double mExpiryDelay = 0.0;
        std::unique_ptr<SceneManager> mSceneManager;
        std::unique_ptr<ImageManager> mImageManager;
        std::unique_ptr<NifFileManager> mNifFileManager;

        // Store the base classes separately to get convenient access to the common interface
        // Here users can register their own resourcemanager as well
        std::vector<BaseResourceManager*> mResourceManagers;

        const VFS::Manager* mVFS;

        ResourceSystem(const ResourceSystem&);
        void operator = (const ResourceSystem&);
    };

}

#endif
