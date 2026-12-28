#ifndef VSGOPENMW_VSGADAPTERS_NIF_NIF_H
#define VSGOPENMW_VSGADAPTERS_NIF_NIF_H

#include <functional>
#include <string>

#include <vsg/io/ReaderWriter.h>

namespace Pipeline
{
    class Builder;
}

namespace VFS
{
    class Manager;
}

namespace vsgAdapters
{
    /*
     * Reads VER_MW nif file into vsg::Node or throws.
     * Depends on nif, animation, pipeline.
     */
    // template<int NifVersion>
    class nif : public vsg::ReaderWriter
    {
        const Pipeline::Builder& mBuilder;
        vsg::ref_ptr<const vsg::Options> mImageOptions;

    public:
        // Also read models of later games, the setting "load unsupported nif files"
        static void setLoadUnsupportedFiles(bool load);

        // Adds normal and specular maps to models by the file name of their texture: foo_nh.dds or foo_n.dds, and
        // foo_spec.dds for foo.dds. See the [Shaders] settings.
        struct AutoMaps
        {
            const VFS::Manager* vfs = nullptr;
            // VFS::Manager::exists. This is a function because the NIF reader can't be compiled together with the header of
            // the manager, they define Files::IStreamPtr differently.
            std::function<bool(const std::string&)> exists;
            bool normalMaps = false;
            bool specularMaps = false;
            std::string normalPattern = "_n";
            std::string normalHeightPattern = "_nh";
            std::string specularPattern = "_spec";
        };

        nif(const Pipeline::Builder& builder, vsg::ref_ptr<const vsg::Options> imageOptions, int computeBin, int depthSortedBin,
            const AutoMaps& autoMaps)
            : mBuilder(builder)
            , mImageOptions(imageOptions)
            , mComputeBin(computeBin)
            , mDepthSortedBin(depthSortedBin)
            , mAutoMaps(autoMaps)
        {
        }
        vsg::ref_ptr<vsg::Object> read(std::istream&, vsg::ref_ptr<const vsg::Options> = {}) const override;

        bool getFeatures(Features& features) const override;

        /// Whether or not nodes marked as "MRK" should be shown.
        /// These should be hidden ingame, but visible in the editor.
        bool showMarkers = false;

        // Mask to use for nodes that ignore the crosshair intersection.
        // This is used for NiCollisionSwitch nodes with NiCollisionSwitch state set to disabled.
        unsigned int intersectionDisabledMask = ~0;

        const int mComputeBin;
        const int mDepthSortedBin;
        const AutoMaps mAutoMaps;
    };
}

#endif
