#ifndef VSGOPENMW_VSGUTIL_CAMERADISTANCEINTERSECTOR_H
#define VSGOPENMW_VSGUTIL_CAMERADISTANCEINTERSECTOR_H

#include <algorithm>
#include <cmath>
#include <typeinfo>
#include <unordered_map>

#include <vsg/state/ArrayState.h>
#include <vsg/utils/LineSegmentIntersector.h>

namespace vsgUtil
{
    /*
     * Adds maximum distance to LineSegmentIntersector(Camera).
     */
    class CameraDistanceIntersector : public vsg::LineSegmentIntersector
    {
    public:
        CameraDistanceIntersector(const vsg::Camera& camera, float nX, float nY, double maxDistance)
            : vsg::LineSegmentIntersector(camera, static_cast<int32_t>(nX * camera.getViewport().width), static_cast<int32_t>(nY * camera.getViewport().height))
        {
            // The distance is measured along the view axis, not along the ray, so it reaches equally deep at the
            // edges of the screen. The first segment is in eye space, the others share the same ratio.
            const auto& eye = _lineSegmentStack.front();
            const double dz = eye.end.z - eye.start.z;
            if (dz < 0.0 && std::isfinite(dz))
            {
                const double ratio = std::max(0.0, (-maxDistance - eye.start.z) / dz);
                for (auto& segment : _lineSegmentStack)
                    segment.end = segment.start + (segment.end - segment.start) * ratio;
            }
            else
                for (auto& segment : _lineSegmentStack)
                    segment.end = segment.start + vsg::normalize(segment.end - segment.start) * maxDistance;
        }

        // Also find the normal of the hit triangle, in model space. The interpolated vertex normals are no good for
        // placing items: near the edge of a shelf they lean towards the front.
        bool faceNormals = false;
        std::unordered_map<const Intersection*, vsg::dvec3> localFaceNormals;

        bool intersectDraw(uint32_t firstVertex, uint32_t vertexCount, uint32_t firstInstance, uint32_t instanceCount) override
        {
            const size_t before = intersections.size();
            const bool hit = vsg::LineSegmentIntersector::intersectDraw(firstVertex, vertexCount, firstInstance, instanceCount);
            if (faceNormals && intersections.size() > before)
                recordFaceNormals(before);
            return hit;
        }

        // Skip meshes whose bounding box is not hit. Only for plain vertex arrays, skinned meshes and terrain
        // compute their vertices on demand.
        bool intersectDrawIndexed(uint32_t firstIndex, uint32_t indexCount, uint32_t firstInstance, uint32_t instanceCount) override
        {
            if (instanceCount <= 1 && indexCount >= 3)
            {
                auto& arrayState = *arrayStateStack.back();
                if (arrayState.vertices && arrayState.topology == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST
                    && typeid(arrayState) == typeid(vsg::ArrayState))
                {
                    const auto& segment = _lineSegmentStack.back();
                    if (!segmentHitsBox(segment.start, segment.end, localBox(*arrayState.vertices)))
                        return false;
                }
            }
            const size_t before = intersections.size();
            const bool hit = vsg::LineSegmentIntersector::intersectDrawIndexed(firstIndex, indexCount, firstInstance, instanceCount);
            if (faceNormals && intersections.size() > before)
                recordFaceNormals(before);
            return hit;
        }

        // Whether the current segment could hit anything inside the box
        bool segmentMayHit(const vsg::dbox& box) const
        {
            const auto& segment = _lineSegmentStack.back();
            return segmentHitsBox(segment.start, segment.end, box);
        }

        const vsg::dvec3& segmentStart() const { return _lineSegmentStack.back().start; }
        const vsg::dvec3& segmentEnd() const { return _lineSegmentStack.back().end; }

    private:
        void recordFaceNormals(size_t first)
        {
            auto& arrayState = *arrayStateStack.back();
            vsg::ref_ptr<const vsg::vec3Array> vertices;
            uint32_t instance = 0;
            for (size_t i = first; i < intersections.size(); ++i)
            {
                const Intersection& hit = *intersections[i];
                if (hit.indexRatios.size() < 3)
                    continue;
                if (!vertices || hit.instanceIndex != instance)
                {
                    instance = hit.instanceIndex;
                    vertices = arrayState.vertexArray(instance);
                }
                if (!vertices)
                    continue;
                const uint32_t i0 = hit.indexRatios[0].index, i1 = hit.indexRatios[1].index, i2 = hit.indexRatios[2].index;
                if (i0 >= vertices->size() || i1 >= vertices->size() || i2 >= vertices->size())
                    continue;
                const vsg::dvec3 v0(vertices->at(i0)), v1(vertices->at(i1)), v2(vertices->at(i2));
                const vsg::dvec3 n = vsg::cross(v1 - v0, v2 - v0);
                const double length = vsg::length(n);
                if (length > 0.0)
                    localFaceNormals[intersections[i].get()] = n / length;
            }
        }

        static constexpr size_t sBoxCacheLimit = 512;

        static const vsg::dbox& localBox(const vsg::vec3Array& vertices)
        {
            struct Entry
            {
                vsg::ref_ptr<const vsg::vec3Array> array;
                vsg::ModifiedCount modified;
                vsg::dbox box;
            };
            static thread_local std::unordered_map<const vsg::vec3Array*, Entry> cache;
            auto found = cache.find(&vertices);
            if (found == cache.end())
            {
                if (cache.size() >= sBoxCacheLimit)
                    cache.clear();
                found = cache.emplace(&vertices, Entry{}).first;
                found->second.array = vsg::ref_ptr<const vsg::vec3Array>(&vertices);
                vertices.getModifiedCount(found->second.modified);
                found->second.box = computeBox(vertices);
            }
            else if (vertices.getModifiedCount(found->second.modified))
                found->second.box = computeBox(vertices);
            return found->second.box;
        }

        static vsg::dbox computeBox(const vsg::vec3Array& vertices)
        {
            vsg::dbox box;
            for (const auto& v : vertices)
                box.add(vsg::dvec3(v));
            return box;
        }

        static bool segmentHitsBox(const vsg::dvec3& start, const vsg::dvec3& end, const vsg::dbox& box)
        {
            if (!box.valid())
                return true; // no vertices
            const vsg::dvec3 dir = end - start;
            double t0 = 0.0;
            double t1 = 1.0;
            for (int i = 0; i < 3; ++i)
            {
                // tolerance for rounding errors
                const double pad = 1e-6 * ((box.max[i] - box.min[i]) + std::abs(box.max[i]) + std::abs(box.min[i])) + 1e-6;
                const double lo = box.min[i] - pad;
                const double hi = box.max[i] + pad;
                if (dir[i] == 0.0)
                {
                    if (start[i] < lo || start[i] > hi)
                        return false;
                    continue;
                }
                double a = (lo - start[i]) / dir[i];
                double b = (hi - start[i]) / dir[i];
                if (a > b)
                    std::swap(a, b);
                t0 = std::max(t0, a);
                t1 = std::min(t1, b);
                if (t0 > t1)
                    return false;
            }
            return true;
        }
    };
}

#endif
