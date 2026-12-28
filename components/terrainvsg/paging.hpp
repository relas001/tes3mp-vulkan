#ifndef VSGOPENMW_TERRAIN_PAGING_H
#define VSGOPENMW_TERRAIN_PAGING_H

#include <functional>
#include <memory>

#include <vsg/io/Options.h>
#include <vsg/maths/vec4.h>
#include <vsg/state/Sampler.h>

#include <components/vsgutil/arraytexture.hpp>
#include <components/vsgutil/compileop.hpp>
#include <components/vsgutil/compilecontext.hpp>

#include "view.hpp"

namespace TerrainVsg
{
    class Storage;
    class Builder;
    class ViewData;

    /**
     * @brief Terrain implementation that draws cells in batches, with geometry LOD
     * @note The const implementation must be thread safe.
     */
    class Paging
    {
    public:
        Paging(vsg::ref_ptr<vsgUtil::CompileContext> compile, vsg::ref_ptr<const vsg::Options> imageOptions, vsg::ref_ptr<const vsg::Options> shaderOptions, vsg::ref_ptr<vsg::Sampler> samplerOptions);
        ~Paging();

        float lodFactor = 1;
        int vertexLodMod = 0;

        /// @param storage Storage instance to get terrain data from (heights, normals, colors, textures..)
        /// @param limits What the GPU allows for the ground textures
        void setStorage(Storage* storage, const vsgUtil::ArrayTextureLimits& limits);

        std::unique_ptr<View> createView() const;
        // Fill in view with just the specified cell without LOD, reusing batch data created for referenceViewDistance.
        // Return a CompileOp that can be run straight away, or added to an OperationThread if care is taken to avoid data races.
        vsg::ref_ptr<vsgUtil::CompileOp> updateViewForCell(View& v, const vsg::ivec2& cell, float referenceViewDistance) const;
        // True if updateView() would change the view
        bool isOutdated(const View& view, const vsg::dvec3& viewPoint, float viewDistance, const vsg::ivec4& grid) const;

        // Fill in view with LOD for specified view point and distance.
        // The cells of the grid (x, y of the first cell and x, y after the last one) are filled in at any distance.
        // Return a CompileOp that can be run straight away, or added to an OperationThread if care is taken to avoid data races.
        vsg::ref_ptr<vsgUtil::CompileOp> updateView(View& view, const vsg::dvec3& viewPoint, float viewDistance, const vsg::ivec4& grid, bool preload=false) const;
        void clearView(View& view) const;

        // Calls the function for all parts of the view with ground below the given height, with their corners in world
        // coordinates
        void visitLowGround(const View& view, float height, const std::function<void(const vsg::dvec2& min, const vsg::dvec2& max)>& function) const;

        void pruneCache() const;

    protected:
        Storage* mStorage;
        std::unique_ptr<Builder> mBuilder;
        vsg::ref_ptr<vsgUtil::CompileContext> mCompile;
        const int mMaxBatchSize = 16;
        int getBatchSize(float cellViewDist)const;
    };
}

#endif
