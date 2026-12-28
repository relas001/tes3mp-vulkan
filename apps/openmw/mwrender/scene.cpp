#include "scene.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <mutex>
#include <set>
#include <typeinfo>

#include <vsg/core/ConstVisitor.h>
#include <vsg/core/Objects.h>
#include <vsg/io/Options.h>
#include <vsg/maths/box.h>
#include <vsg/nodes/CullNode.h>
#include <vsg/nodes/DepthSorted.h>
#include <vsg/nodes/StateGroup.h>
#include <vsg/nodes/Switch.h>
#include <vsg/utils/Intersector.h>

#include <components/animation/publishpose.hpp>
#include <components/animation/skin.hpp>
#include <components/animation/softwareskin.hpp>
#include <components/animation/transform.hpp>
#include <components/debug/debuglog.hpp>
#include <components/esm3/loadacti.hpp>
#include <components/esm3/loadcrea.hpp>
#include <components/esm3/loaddoor.hpp>
#include <components/esm3/loadligh.hpp>
#include <components/esm3/loadstat.hpp>
#include <components/mwanimation/create.hpp>
#include <components/mwanimation/rootbound.hpp>
#include <components/vsgadapters/osgcompat.hpp>
#include <components/vsgutil/cameradistanceintersector.hpp>
#include <components/vsgutil/compilecontext.hpp>
#include <components/vsgutil/name.hpp>
#include <components/vsgutil/operation.hpp>
#include <components/vsgutil/published.hpp>
#include <components/vsgutil/removechild.hpp>
#include <components/vsgutil/scenegeneration.hpp>
#include <components/vsgutil/updatethreads.hpp>
#include <components/vsgutil/uploadbudget.hpp>

#include "../mwbase/environment.hpp"
#include "../mwbase/world.hpp"

#include "../mwworld/class.hpp"
#include "../mwworld/inventorystore.hpp"
#include "../mwworld/ptr.hpp"

#include "custombones.hpp"
#include "env.hpp"
#include "itemlight.hpp"
#include "mask.hpp"
#include "npc.hpp"
#include "postprocessor.hpp"
#include "staticbatches.hpp"
#include "wieldingcreature.hpp"

namespace
{
    void loadTransform(const MWWorld::Ptr& ptr, Anim::Transform& trafo)
    {
        const float* f = ptr.getRefData().getPosition().pos;
        trafo.translation = { f[0], f[1], f[2] };
        const float scale = ptr.getCellRef().getScale();
        osg::Vec3f scaleVec(scale, scale, scale);
        ptr.getClass().adjustScale(ptr, scaleVec, true);
        trafo.scale = toVsg(scaleVec);
    }

    // The water can be set to reflect only static objects, doors and activators, so they get an additional mask
    vsg::Mask objectMask(const MWWorld::Ptr& ptr)
    {
        const std::string& type = ptr.getTypeName();
        if (type == typeid(ESM::Static).name() || type == typeid(ESM::Door).name()
            || type == typeid(ESM::Activator).name())
            return MWRender::Mask_Object | MWRender::Mask_Static;
        return MWRender::Mask_Object;
    }
}

namespace MWRender
{
    namespace
    {
        constexpr auto sCompileBudget = std::chrono::microseconds(3000);
        // The number of objects compiled at once adapts to the time they take. A new shader variant can take much
        // longer than usual.
        constexpr size_t sCompileChunkMin = 1;
        constexpr size_t sCompileChunkMax = 64;
        size_t sCompileChunk = 4;
        // So many new objects are the ones of a new cell
        constexpr size_t sCompileLater = 64;
    }

    struct SkippedObject
    {
        MWAnim::Object* object = nullptr;
        size_t firstSkin = 0;
        size_t endSkin = 0;
    };

    // Actors nobody has seen lately. Their skins are not calculated, see Scene::catchUpSkins.
    struct SkinSkip
    {
        Anim::SkinSkipSink sink;
        std::vector<SkippedObject> objects;

        void clear()
        {
            sink.skins.clear();
            objects.clear();
        }
    };

    namespace
    {
        void updateObjects(const std::vector<MWAnim::Object*>& list, size_t begin, size_t end, float dt, SkinSkip* skip,
            std::vector<vsg::ref_ptr<const vsg::Node>>& changed, uint64_t recordInFlight)
        {
            // The next objects are prefetched in three steps, because the address of each one comes from the
            // previous one
            for (size_t i = begin; i < end; ++i)
            {
                if (i + 12 < end)
                    MWAnim::prefetchObject(*list[i + 12]);
                if (i + 6 < end)
                    MWAnim::prefetchRoot(*list[i + 6]);
                if (i + 2 < end)
                    MWAnim::prefetchRootChildren(*list[i + 2]);
                MWAnim::Object* o = list[i];
                if (MWAnim::rootBoundUnchanged(*o))
                    continue;
                if (MWAnim::rootBatchOutdated(*o))
                    changed.emplace_back(o->transform());
                o->applyPose();
                // Nobody saw this actor in the last frame, so leave out the skin. Everything else has to be updated
                // as usual, because it depends on the time.
                if (skip && MWAnim::rootRecordedFrame(*o) + 1 < recordInFlight)
                {
                    const size_t first = skip->sink.skins.size();
                    Anim::sSkinSkipSink = &skip->sink;
                    o->update(dt);
                    Anim::sSkinSkipSink = nullptr;
                    MWAnim::refreshRootBound(*o);
                    skip->objects.push_back({ o, first, skip->sink.skins.size() });
                    continue;
                }
                o->update(dt);
                MWAnim::refreshRootBound(*o);
                if (o->transform())
                    MWAnim::publishRootPose(*o, recordInFlight + 1);
            }
        }
    }

    struct Scene::Cell
    {
        bool actors = false;
        vsg::ref_ptr<vsgUtil::PublishedSwitch> group;
        Objects objects;
        // The same as objects, but iterating a map every frame is slow
        std::vector<MWAnim::Object*> list;
        bool listDirty = true;

        // Most objects never change. Once all of them were updated after a change of the scene, only those that move
        // by themselves come next, and the ones that somebody has asked for in the meantime, see getObject().
        std::vector<MWAnim::Object*> moving;
        size_t alwaysMoving = 0; // the others are at the end of the list
        std::vector<MWAnim::Object*> touched;
        uint64_t generation = 0;

        // The objects for this update
        const std::vector<MWAnim::Object*>& next(uint64_t sceneGeneration)
        {
            if (listDirty)
            {
                list.clear();
                list.reserve(objects.size());
                for (auto& [p, o] : objects)
                    list.push_back(o.get());
            }
            if (actors)
            {
                listDirty = false;
                return list;
            }
            if (listDirty || generation != sceneGeneration)
            {
                listDirty = false;
                generation = sceneGeneration;
                moving.clear();
                touched.clear();
                for (MWAnim::Object* o : list)
                {
                    o->updateQueued = !MWAnim::isStatic(*o);
                    if (o->updateQueued)
                        moving.push_back(o);
                }
                alwaysMoving = moving.size();
                return list;
            }
            moving.resize(alwaysMoving);
            for (MWAnim::Object* o : touched)
            {
                if (!MWAnim::isStatic(*o))
                    moving.push_back(o);
            }
            alwaysMoving = moving.size();
            for (MWAnim::Object* o : touched)
            {
                if (MWAnim::isStatic(*o))
                {
                    o->updateQueued = false;
                    moving.push_back(o);
                }
            }
            touched.clear();
            return moving;
        }
    };

    // Runs in every update thread and takes one batch after the other
    class Scene::BatchRunner : public vsg::Operation
    {
    public:
        explicit BatchRunner(Scene& scene)
            : mScene(scene)
        {
        }
        SkinSkip skip;
        std::vector<vsg::ref_ptr<const vsg::Node>> changed; // for StaticBatches
        void run() override { mScene.runBatches(*this); }

    private:
        Scene& mScene;
    };

    namespace
    {
        // Every error only once, it would come again in every frame
        void logUpdateError(const std::string& what)
        {
            static std::mutex mutex;
            static std::set<std::string> logged;
            std::lock_guard lock(mutex);
            if (logged.insert(what).second)
                Log(Debug::Error) << "Error while updating an object: " << what;
        }
    }

    void Scene::runBatches(BatchRunner& runner)
    {
        const uint64_t recordInFlight = Anim::sRecordFrame.load(std::memory_order_relaxed);
        const size_t count = mBatches.size();
        for (size_t b; (b = mNextBatch.fetch_add(1, std::memory_order_relaxed)) < count;)
        {
            const UpdateBatch& batch = mBatches[b];
            try
            {
                updateObjects(*batch.list, batch.begin, batch.end, mBatchDt, batch.actors ? &runner.skip : nullptr,
                    runner.changed, recordInFlight);
            }
            catch (const std::exception& e)
            {
                Anim::sSkinSkipSink = nullptr;
                logUpdateError(e.what());
            }
            if (mFinishedBatches.fetch_add(1, std::memory_order_acq_rel) + 1 == count)
                mFinishedBatches.notify_all();
        }
    }

    namespace
    {
        // The field of view of the camera without the far plane
        struct ViewFrustum
        {
            vsg::dvec4 planes[5];

            explicit ViewFrustum(const vsg::dmat4& viewProjection)
            {
                auto row = [&viewProjection](int r) {
                    return vsg::dvec4(
                        viewProjection[0][r], viewProjection[1][r], viewProjection[2][r], viewProjection[3][r]);
                };
                const vsg::dvec4 x = row(0), y = row(1), w = row(3);
                planes[0] = w + x;
                planes[1] = w - x;
                planes[2] = w + y;
                planes[3] = w - y;
                planes[4] = w;
                for (auto& plane : planes)
                {
                    const double length = std::sqrt(plane.x * plane.x + plane.y * plane.y + plane.z * plane.z);
                    if (length > 0.0)
                        plane = plane / length;
                }
            }

            static double distance(const vsg::dvec4& plane, const vsg::dvec3& point)
            {
                return plane.x * point.x + plane.y * point.y + plane.z * point.z + plane.w;
            }

            // Distance from the camera along the line of sight
            double depth(const vsg::dvec3& point) const { return distance(planes[4], point); }

            bool contains(const vsg::dsphere& sphere) const
            {
                for (const auto& plane : planes)
                    if (distance(plane, sphere.center) < -sphere.radius)
                        return false;
                return true;
            }
        };

        void applySkippedSkins(SkinSkip& skip, const SkippedObject& entry, uint64_t frame)
        {
            for (size_t i = entry.firstSkin; i < entry.endSkin; ++i)
            {
                auto [skin, array] = skip.sink.skins[i];
                skin->apply(*array, 0.f);
                array->dirty();
            }
            if (entry.object->transform())
                MWAnim::publishRootPose(*entry.object, frame);
        }
    }

    void Scene::catchUpSkins(const vsg::dmat4& viewProj, bool keepOutOfView)
    {
        const ViewFrustum frustum(viewProj);
        const uint64_t frame = Anim::nextRecordFrame();
        mLateSkins->clear();
        mLateSkinsFrame = keepOutOfView ? frame : 0;
        auto handle = [&](SkinSkip& skip) {
            for (const SkippedObject& entry : skip.objects)
            {
                vsg::dsphere sphere;
                if (MWAnim::rootCullSphere(*entry.object, sphere) && !frustum.contains(sphere))
                {
                    if (keepOutOfView)
                    {
                        SkippedObject late = entry;
                        late.firstSkin = mLateSkins->sink.skins.size();
                        mLateSkins->sink.skins.insert(mLateSkins->sink.skins.end(),
                            skip.sink.skins.begin() + entry.firstSkin, skip.sink.skins.begin() + entry.endSkin);
                        late.endSkin = mLateSkins->sink.skins.size();
                        mLateSkins->objects.push_back(late);
                    }
                    continue;
                }
                applySkippedSkins(skip, entry, frame);
            }
            skip.clear();
        };
        for (auto& runner : mBatchRunners)
            handle(runner->skip);
    }

    void Scene::updateAll()
    {
        startUpdate(0.f);
        finishUpdate();
        const uint64_t frame = Anim::nextRecordFrame();
        for (auto& runner : mBatchRunners)
        {
            for (const SkippedObject& entry : runner->skip.objects)
                applySkippedSkins(runner->skip, entry, frame);
            runner->skip.clear();
        }
    }

    void Scene::catchUpLatchedSkins(const vsg::dmat4& viewProj, uint64_t frame)
    {
        if (frame == mLateSkinsFrame && !mLateSkins->objects.empty())
        {
            const ViewFrustum frustum(viewProj);
            for (const SkippedObject& entry : mLateSkins->objects)
            {
                vsg::dsphere sphere;
                if (MWAnim::rootCullSphere(*entry.object, sphere) && !frustum.contains(sphere))
                    continue;
                applySkippedSkins(*mLateSkins, entry, frame);
            }
        }
        mLateSkins->clear();
        mLateSkinsFrame = 0;
    }

    // The space an actor takes up on the screen, for the motion vectors. It consists of the bones with some margin
    // for the body and of the rigid parts such as weapons, shields or the head. The bounds of the skin can't be
    // used, they are several times larger than the body.
    // Walking through the nodes every frame is expensive, so the transforms and parts are kept in a list. It's
    // rebuilt when the children of the root have changed, and from time to time if anything else in the scene has
    // changed. Until then a removed part only makes the space a bit larger.
    namespace
    {
        constexpr double sBoneMargin = 20.0; // thickness of the body around a bone
        // Farther away a moving arm is only a few pixels
        constexpr double sPartsDistance = 2000.0;

        struct ExtentPlan
        {
            struct TransformEntry
            {
                vsg::ref_ptr<const vsg::Transform> node;
                int parent = -1; // index in transforms, -1 is the root
            };
            struct PartEntry
            {
                vsg::ref_ptr<const vsg::Node> node; // keeps the bound alive
                const vsg::dsphere* bound = nullptr;
                int transform = -1;
            };
            std::vector<TransformEntry> transforms; // parents come first
            std::vector<PartEntry> parts;
            // Bones of the skin with a sphere around their vertices. A bone that is used by several meshes has one
            // entry with a common sphere.
            struct BoneEntry
            {
                vsg::dsphere sphere;
                int transform = -1;
            };
            std::vector<BoneEntry> bones;
            // World matrices of the bones and parts in the frame partWorldsFrame
            std::vector<vsg::dmat4> partWorlds;
            uint64_t partWorldsFrame = 0;
            const void* childData = nullptr;
            size_t childCount = 0;
            uint64_t generation = 0;
            bool built = false;
        };

        // The state of a skinned mesh has a SoftwareSkin, see Anim::Skin::link
        bool skinned(const vsg::Node* node)
        {
            for (int depth = 0; node && depth < 4; ++depth)
            {
                if (auto group = dynamic_cast<const vsg::StateGroup*>(node))
                    return dynamic_cast<const Anim::SoftwareSkin*>(group->prototypeArrayState.get()) != nullptr;
                auto plain = dynamic_cast<const vsg::Group*>(node);
                node = plain && plain->children.size() == 1 ? plain->children[0].get() : nullptr;
            }
            return false;
        }

        // Includes hidden nodes, they can be shown without any change of the scene
        class ExtentPlanBuilder : public vsg::ConstVisitor
        {
        public:
            explicit ExtentPlanBuilder(ExtentPlan& plan)
                : mPlan(plan)
            {
                overrideMask = vsg::MASK_ALL;
            }

            void apply(const vsg::Node& node) override { node.traverse(*this); }
            void apply(const vsg::StateGroup& group) override
            {
                if (auto soft = dynamic_cast<const Anim::SoftwareSkin*>(group.prototypeArrayState.get()))
                    if (auto skin = soft->skin())
                        skins.push_back(skin);
                for (const auto& child : group.children)
                    child->accept(*this);
            }

            std::vector<vsg::ref_ptr<const Anim::Skin>> skins;
            void apply(const vsg::Command&) override {}
            void apply(const vsg::Transform& transform) override
            {
                const int index = static_cast<int>(mPlan.transforms.size());
                mPlan.transforms.push_back({ vsg::ref_ptr<const vsg::Transform>(&transform), mCurrent });
                const int parent = mCurrent;
                mCurrent = index;
                transform.traverse(*this);
                mCurrent = parent;
            }
            void apply(const vsg::CullNode& node) override { addPart(node, node.bound, node.child.get()); }
            void apply(const vsg::DepthSorted& node) override { addPart(node, node.bound, node.child.get()); }

        private:
            ExtentPlan& mPlan;
            int mCurrent = -1;

            void addPart(const vsg::Node& node, const vsg::dsphere& bound, const vsg::Node* child)
            {
                if (!skinned(child))
                    mPlan.parts.push_back({ vsg::ref_ptr<const vsg::Node>(&node), &bound, mCurrent });
            }
        };

        // Returns a sphere around both spheres
        vsg::dsphere mergeSpheres(const vsg::dsphere& a, const vsg::dsphere& b)
        {
            if (!a.valid())
                return b;
            if (!b.valid())
                return a;
            const vsg::dvec3 offset = b.center - a.center;
            const double distance = vsg::length(offset);
            if (distance + b.radius <= a.radius)
                return a;
            if (distance + a.radius <= b.radius)
                return b;
            const double radius = (distance + a.radius + b.radius) * 0.5;
            const vsg::dvec3 center = distance > 0.0 ? a.center + offset * ((radius - a.radius) / distance) : a.center;
            return vsg::dsphere(center, radius);
        }

        void buildPlan(ExtentPlan& plan, const vsg::Group& root, uint64_t generation)
        {
            plan.transforms.clear();
            plan.parts.clear();
            plan.bones.clear();
            plan.partWorlds.clear(); // the indices have changed
            ExtentPlanBuilder builder(plan);
            for (const auto& child : root.children)
                child->accept(builder);
            // Find the transforms of the bones and merge the spheres of the same bone
            if (!builder.skins.empty())
            {
                std::unordered_map<const vsg::Transform*, int> index;
                for (size_t i = 0; i < plan.transforms.size(); ++i)
                    index[plan.transforms[i].node.get()] = static_cast<int>(i);
                std::unordered_map<int, vsg::dsphere> spheres;
                for (const auto& skin : builder.skins)
                {
                    for (size_t bone = 0; bone < skin->bones.size(); ++bone)
                    {
                        const vsg::dsphere& sphere = skin->bones[bone].bounds;
                        const Anim::Transform* node = skin->boneNode(bone);
                        if (!node || !sphere.valid() || sphere.radius <= 0.0)
                            continue;
                        const auto found = index.find(node);
                        if (found == index.end())
                            continue;
                        auto& merged = spheres[found->second];
                        merged = mergeSpheres(merged, sphere);
                    }
                }
                plan.bones.reserve(spheres.size());
                for (const auto& [transform, sphere] : spheres)
                    plan.bones.push_back({ sphere, transform });
                // unordered_map has no fixed order
                std::sort(plan.bones.begin(), plan.bones.end(),
                    [](const ExtentPlan::BoneEntry& a, const ExtentPlan::BoneEntry& b) { return a.transform < b.transform; });
            }
            plan.childData = root.children.data();
            plan.childCount = root.children.size();
            plan.generation = generation;
            plan.built = true;
        }

        void evaluatePlan(const ExtentPlan& plan, std::vector<vsg::dmat4>& matrices, vsg::dbox& box)
        {
            const vsg::dmat4 identity;
            const vsg::dvec3 margin(sBoneMargin, sBoneMargin, sBoneMargin);
            matrices.resize(plan.transforms.size());
            for (size_t i = 0; i < plan.transforms.size(); ++i)
            {
                const ExtentPlan::TransformEntry& entry = plan.transforms[i];
                matrices[i] = entry.node->transform(entry.parent < 0 ? identity : matrices[entry.parent]);
                const vsg::dvec3 origin(matrices[i][3][0], matrices[i][3][1], matrices[i][3][2]);
                box.add(origin - margin);
                box.add(origin + margin);
            }
            for (const ExtentPlan::PartEntry& part : plan.parts)
            {
                const vsg::dsphere& sphere = *part.bound;
                if (!sphere.valid())
                    continue;
                const vsg::dmat4& matrix = part.transform < 0 ? identity : matrices[part.transform];
                const vsg::dvec3 center = matrix * sphere.center;
                double scale2 = 0.0;
                for (int i = 0; i < 3; ++i)
                    scale2 = std::max(scale2, vsg::length2(vsg::dvec3(matrix[i][0], matrix[i][1], matrix[i][2])));
                const double radius = sphere.radius * std::sqrt(scale2);
                const vsg::dvec3 extent(radius, radius, radius);
                box.add(center - extent);
                box.add(center + extent);
            }
        }
    }

    struct Scene::ExtentPlans
    {
        std::unordered_map<const MWAnim::Object*, ExtentPlan> plans;
        std::vector<vsg::dmat4> matrices; // shared by all actors
    };

    Scene::Scene(size_t updateThreads)
    {
        mActorGroup = vsgUtil::PublishedSwitch::create();
        mObjectGroup = StaticBatches::Cells::create();
        mUpdateThreads = vsgUtil::UpdateThreads::create(updateThreads);
        mLateSkins = std::make_unique<SkinSkip>();
        for (size_t i = 0; i < mUpdateThreads->numThreads() + 1; ++i)
            mBatchRunners.push_back(vsg::ref_ptr<BatchRunner>(new BatchRunner(*this)));
    }

    Scene::~Scene()
    {
        mUpdateThreads->waitIdle();
    }

    vsg::ref_ptr<vsg::Node> Scene::getObjects()
    {
        return mObjectGroup;
    }

    vsg::ref_ptr<vsg::Node> Scene::getActors()
    {
        return mActorGroup;
    }

    // Rays skip a whole cell if they miss the box around its objects. Otherwise the ray under the crosshair would
    // have to test thousands of objects every frame. The box is calculated when a ray needs it and something in the
    // cell has changed.
    namespace
    {
        class ObjectCellSwitch : public vsg::Inherit<StaticBatches::Cell, ObjectCellSwitch>
        {
        public:
            mutable MWAnim::RayCell rayCell;

            using Inherit::accept;
            // Inherit would replace it
            void accept(vsg::RecordTraversal& visitor) const override { StaticBatches::Cell::accept(visitor); }
            void accept(vsg::ConstVisitor& visitor) const override
            {
                if (MWAnim::isGameRay(visitor))
                {
                    if (rayCell.dirty.load(std::memory_order_relaxed))
                        recomputeRayCell();
                    if (!rayCell.unbounded)
                    {
                        if (!rayMayHit(visitor))
                            return;
                        auto camera = dynamic_cast<vsgUtil::CameraDistanceIntersector*>(&visitor);
                        if (camera && MWAnim::raySpheresCurrent())
                        {
                            visitObjectsNear(*camera);
                            return;
                        }
                    }
                }
                Inherit::accept(visitor);
            }

        private:
            void recomputeRayCell() const
            {
                vsg::dbox box;
                bool unbounded = false;
                std::vector<std::pair<size_t, vsg::dsphere>> spheres;
                for (size_t i = 0; i < children.size(); ++i)
                {
                    const auto& child = children[i];
                    if (!child.node)
                        continue;
                    bool isRoot = false;
                    vsg::dsphere sphere;
                    MWAnim::setRootRayIndex(*child.node, i);
                    if (MWAnim::rootRaySphere(*child.node, sphere, isRoot))
                    {
                        const vsg::dvec3 r(sphere.radius, sphere.radius, sphere.radius);
                        box.add(sphere.center - r);
                        box.add(sphere.center + r);
                        spheres.emplace_back(i, sphere);
                    }
                    else if (!isRoot)
                    {
                        unbounded = true; // not an object, so the bounds are unknown
                        break;
                    }
                    // A root without a sphere has no geometry
                }
                rayCell.box = box;
                rayCell.origin = box.valid() ? (box.min + box.max) * 0.5 : vsg::dvec3();
                rayCell.spheres.assign(children.size(), {});
                for (const auto& [i, sphere] : spheres)
                    rayCell.setSphere(i, sphere);
                rayCell.unbounded = unbounded;
                rayCell.dirty.store(false, std::memory_order_relaxed);
            }

            void visitObjectsNear(vsgUtil::CameraDistanceIntersector& visitor) const
            {
                const vsg::vec3 start(visitor.segmentStart() - rayCell.origin);
                const vsg::vec3 dir(visitor.segmentEnd() - visitor.segmentStart());
                const float length2 = vsg::length2(dir);
                const float inverse = length2 > 0.f ? 1.f / length2 : 0.f;
                for (size_t i = 0; i < rayCell.spheres.size(); ++i)
                {
                    const MWAnim::RayCell::Sphere& sphere = rayCell.spheres[i];
                    if (sphere.radius < 0.f)
                        continue;
                    // Distance between the center and the segment
                    const vsg::vec3 center(sphere.x - start.x, sphere.y - start.y, sphere.z - start.z);
                    const float t = std::clamp(vsg::dot(center, dir) * inverse, 0.f, 1.f);
                    if (vsg::length2(center - dir * t) > sphere.radius * sphere.radius)
                        continue;
                    const auto& child = children[i];
                    if ((visitor.traversalMask & (visitor.overrideMask | child.mask)) != vsg::MASK_OFF)
                        child.node->accept(visitor);
                }
            }

            bool rayMayHit(vsg::ConstVisitor& visitor) const
            {
                const vsg::dbox& box = rayCell.box;
                if (!box.valid())
                    return false; // nothing to hit
                // There are no transforms above the cells, so the ray is in world space
                if (auto camera = dynamic_cast<vsgUtil::CameraDistanceIntersector*>(&visitor))
                    return camera->segmentMayHit(box);
                auto& intersector = static_cast<vsg::Intersector&>(visitor);
                const vsg::dvec3 center = (box.min + box.max) * 0.5;
                const double radius = vsg::length(box.max - box.min) * 0.5;
                return intersector.intersects(vsg::dsphere(center, radius * 1.0001 + 1e-3));
            }
        };

        MWAnim::RayCell* rayCellOf(const vsg::ref_ptr<vsgUtil::PublishedSwitch>& group)
        {
            auto cell = dynamic_cast<ObjectCellSwitch*>(group.get());
            return cell ? &cell->rayCell : nullptr;
        }
    }

    Scene::Cell& Scene::getOrCreateCell(const MWWorld::Ptr& ptr, bool actor)
    {
        finishUpdate();
        auto& map = actor ? mActorCells : mObjectCells;
        auto found = map.find(ptr.getCell());
        if (found == map.end())
        {
            vsg::ref_ptr<vsgUtil::PublishedSwitch> cellnode = actor
                ? vsgUtil::PublishedSwitch::create()
                : vsg::ref_ptr<vsgUtil::PublishedSwitch>(ObjectCellSwitch::create());
            auto& cell = map[ptr.getCell()];
            cell.group = cellnode;
            cell.actors = actor;
            if (actor)
                mActorGroup->addChild(Mask_Actor, cellnode);
            else
                mObjectGroup->addChild(Mask_Object | Mask_Static, cellnode);
            return cell;
        }
        else
            return found->second;
    }

    Scene::Cell* Scene::getCell(const MWWorld::Ptr& ptr, bool actor)
    {
        auto& map = actor ? mActorCells : mObjectCells;
        auto found = map.find(ptr.getCell());
        if (found != map.end())
            return &found->second;
        return {};
    }

    void Scene::insertModel(const MWWorld::Ptr& ptr, const std::string& mesh, bool allowLight)
    {
        const ESM::Light* light{};
        if (allowLight && ptr.getTypeName() == typeid(ESM::Light).name())
            light = ptr.get<ESM::Light>()->mBase;

        MWAnim::Context& ctx = allowLight ? context : noParticlesContext;

        auto anim = MWAnim::createObject(mesh, ptr.getClass().useAnim(), light, ctx);

        if (anim->animation)
            anim->animation->deferPose(anim.get());
        loadTransform(ptr, *anim->transform());
        ptr.getRefData().setInScene(true);

        if (auto color = getGlowColor(ptr))
        {
            auto sg = createEnv(*color);
            anim->getOrCreateStateGroup()->stateCommands = sg->stateCommands;
        }

        addPendingCompile(anim->node());

        auto& cell = getOrCreateCell(ptr, false);
        cell.group->addChild(objectMask(ptr), anim->node());
        if (MWAnim::RayCell* rayCell = rayCellOf(cell.group))
        {
            MWAnim::setRootRayCell(*anim->node(), rayCell);
            rayCell->dirty.store(true, std::memory_order_relaxed);
        }
        cell.objects.emplace(ptr, std::move(anim));
        cell.listDirty = true;
    }

    void Scene::insertCreature(const MWWorld::Ptr& ptr, const std::string& mesh, bool weaponsShields)
    {
        bool biped = ptr.get<ESM::Creature>()->mBase->mFlags & ESM::Creature::Bipedal;
        vsg::ref_ptr<vsg::Node> model;
        if (biped && useCustomBones() && !mesh.empty())
            model = withCustomBones(context.readActor(mesh), mesh, { context.files.xbaseanim, mesh }, context);
        std::unique_ptr<MWAnim::Object> anim;
        if (weaponsShields)
        {
            anim = MWAnim::createCreature<WieldingCreature>(mesh, biped, context, model);
            static_cast<WieldingCreature&>(*anim).setup(ptr);
        }
        else
            anim = MWAnim::createCreature(mesh, biped, context, model);
        anim->animation->deferPose(anim.get());
        loadTransform(ptr, *anim->transform());
        ptr.getRefData().setInScene(true);

        addPendingCompile(anim->node());

        auto& cell = getOrCreateCell(ptr, true);
        cell.group->addChild(vsg::MASK_ALL, anim->node());
        auto& stored = cell.objects.emplace(ptr, std::move(anim)).first->second;
        cell.listDirty = true;
        addListeners(ptr, *stored, weaponsShields);
    }

    void Scene::insertNPC(const MWWorld::Ptr& ptr)
    {
        auto npc = std::make_unique<Npc>(context, ptr);
        npc->setDeferCompile(true); // once per frame, see Npc::compileDeferred
        std::unique_ptr<MWAnim::Object> anim = std::move(npc);
        anim->animation->deferPose(anim.get());
        loadTransform(ptr, *anim->transform());
        ptr.getRefData().setInScene(true);
        addPendingCompile(anim->node());

        auto& cell = getOrCreateCell(ptr, true);
        cell.group->addChild(vsg::MASK_ALL, anim->node());
        auto& stored = cell.objects.emplace(ptr, std::move(anim)).first->second;
        cell.listDirty = true;
        addListeners(ptr, *stored, true);
    }

    bool Scene::removeObject(const MWWorld::Ptr& ptr)
    {
        // Not being in the scene counts as removed, same as in OpenMW
        if (!ptr.getRefData().isInScene())
            return true;

        finishUpdate();
        auto cell = getCell(ptr, ptr.getClass().isActor());
        if (!cell)
            return false;
        auto iter = cell->objects.find(ptr);
        if (iter != cell->objects.end())
        {
            removeListeners(ptr);
            if (MWAnim::RayCell* rayCell = rayCellOf(cell->group))
                rayCell->dirty.store(true, std::memory_order_relaxed);
            MWAnim::setRootRayCell(*iter->second->node(), nullptr);
            vsgUtil::removeSwitchChild(cell->group, iter->second->node());
            cell->objects.erase(iter);
            cell->listDirty = true;
            ptr.getRefData().setInScene(false);
            return true;
        }
        return false;
    }

    void Scene::removeCell(const MWWorld::CellStore* store)
    {
        finishUpdate();
        auto iter = mActorCells.find(store);
        if (iter != mActorCells.end())
        {
            for (auto& [p, o] : iter->second.objects)
                removeListeners(p);
            vsgUtil::removeSwitchChild(mActorGroup, iter->second.group);
            mActorCells.erase(iter);
        }
        auto iter2 = mObjectCells.find(store);
        if (iter2 != mObjectCells.end())
        {
            auto node = iter2->second.group;
            StaticBatches::retire(static_cast<StaticBatches::Cell&>(*node));
            vsgUtil::removeSwitchChild(mObjectGroup, node);
            mObjectCells.erase(iter2);
            context.compileContext->detach(node); // frames in flight still use it
        }
    }

    void Scene::updatePtr(const MWWorld::Ptr& old, const MWWorld::Ptr& cur)
    {
        bool actor = cur.getClass().isActor();
        auto oldcell = getCell(old, actor);
        if (!oldcell)
            return;
        auto& cell = getOrCreateCell(cur, actor);
        auto iter = oldcell->objects.find(old);
        if (iter != oldcell->objects.end())
        {
            auto& anim = iter->second;
            // Keep the mask, a hidden object has to stay hidden
            vsg::Mask mask = vsg::MASK_ALL;
            for (auto& child : oldcell->group->children)
                if (child.node == anim->node())
                    mask = child.mask;
            cell.group->addChild(mask, anim->node());
            if (MWAnim::RayCell* oldRay = rayCellOf(oldcell->group))
                oldRay->dirty.store(true, std::memory_order_relaxed);
            MWAnim::RayCell* newRay = rayCellOf(cell.group);
            MWAnim::setRootRayCell(*anim->node(), newRay);
            if (newRay)
                newRay->dirty.store(true, std::memory_order_relaxed);
            vsgUtil::removeSwitchChild(oldcell->group, anim->node());
            cell.objects[cur] = std::move(anim);
            oldcell->objects.erase(iter);
            cell.listDirty = true;
            oldcell->listDirty = true;
        }
    }

    // Update the equipment and the carried lights when the inventory changes. OpenMW does this in
    // MWRender::Objects.
    void Scene::addListeners(const MWWorld::Ptr& ptr, MWAnim::Object& anim, bool equipment)
    {
        if (!ptr.getClass().hasInventoryStore(ptr))
        {
            if (ptr.getClass().hasContainerStore(ptr))
                addItemLightsAndListener(anim, ptr.getClass().getContainerStore(ptr));
            return;
        }

        MWWorld::InventoryStore& store = ptr.getClass().getInventoryStore(ptr);
        addItemLightsAndListener(anim, store);
        if (equipment)
        {
            if (auto listener = dynamic_cast<MWWorld::InventoryStoreListener*>(&anim))
                store.setInvListener(listener, ptr);
        }
    }

    void Scene::removeListeners(const MWWorld::Ptr& ptr)
    {
        if (!ptr.getClass().isActor())
            return;
        if (ptr.getClass().hasInventoryStore(ptr))
            ptr.getClass().getInventoryStore(ptr).setInvListener(nullptr, ptr);
        if (ptr.getClass().hasContainerStore(ptr))
            removeListener(ptr.getClass().getContainerStore(ptr));
    }

    MWAnim::Object* Scene::getObject(const MWWorld::Ptr& ptr)
    {
        auto cell = getCell(ptr, ptr.getClass().isActor());
        if (!cell)
            return {};
        auto iter = cell->objects.find(ptr);
        if (iter == cell->objects.end())
            return {};
        MWAnim::Object* object = iter->second.get();
        // The caller may want to move or change it
        if (!cell->actors && !object->updateQueued)
        {
            object->updateQueued = true;
            cell->touched.push_back(object);
        }
        return object;
    }

    void Scene::collectMovingActors(uint64_t frame, const MWAnim::Object* extra, const MWWorld::Ptr& extraPtr,
        const vsg::dmat4& viewProjection, std::vector<MovingObject>& out)
    {
        std::unordered_map<const MWAnim::Object*, vsg::dmat4> next;
        next.reserve(mMovingPrevious.size() + 8);
        const MWBase::World* world = MWBase::Environment::get().getWorld();
        if (!mExtentPlans)
            mExtentPlans = std::make_unique<ExtentPlans>();
        const uint64_t generation = vsgUtil::sceneGeneration();

        const ViewFrustum frustum(viewProjection);

        auto add = [&](const MWAnim::Object& object, const MWWorld::Ptr& ptr) {
            const Anim::Transform* root = object.transform();
            if (!root)
                return;
            // The same matrix the frame will be recorded with
            vsg::dmat4 current = root->t_matrix<double>();
            if (const Anim::Transform::RecordPose* pose = root->recordPose.load(std::memory_order_acquire))
            {
                const Anim::Transform::RecordPose::Slot& slot = pose->slot[frame & 1];
                if (slot.frame == frame)
                    current = slot.dmatrix();
            }
            next[&object] = current;

            const auto found = mMovingPrevious.find(&object);
            if (found == mMovingPrevious.end() || !world)
                return;
            const vsg::dmat4& previous = found->second;
            // An actor can also stand still and swing a weapon
            const bool rootMoved = !(previous == current);
            // More than 10 meters in one frame is a teleport
            const vsg::dvec3 shift(
                current[3][0] - previous[3][0], current[3][1] - previous[3][1], current[3][2] - previous[3][2]);
            if (vsg::length(shift) > 700.0)
                return;

            // The space on the screen, but not smaller than the collision box and not more than 120 units larger: a
            // spear or wings are fine, a huge sphere of an effect is not. It begins 8 units above the feet,
            // otherwise the ground would move together with the actor.
            const osg::Vec3f half = world->getHalfExtents(ptr, true);
            const vsg::dvec3 scale(std::max(1e-3f, root->scale.x), std::max(1e-3f, root->scale.y),
                std::max(1e-3f, root->scale.z));
            const double side = std::max(half.x(), half.y());
            const double height = 2.0 * half.z();
            constexpr double reach = 120.0;

            const vsg::dvec3 center(current[3][0], current[3][1], current[3][2] + std::max(height, 0.0) * 0.5);
            const double radius
                = std::max(200.0, std::sqrt(2.0 * side * side + 0.25 * height * height) + reach + sBoneMargin);
            if (!frustum.contains(vsg::dsphere(center, radius)))
                return;
            const bool isNear = frustum.depth(center) < sPartsDistance;
            if (!rootMoved && !isNear)
                return;

            vsg::dbox box;
            if (side > 0.0 && height > 0.0)
            {
                box.add(vsg::dvec3(-side / scale.x, -side / scale.y, 0.0));
                box.add(vsg::dvec3(side / scale.x, side / scale.y, height / scale.z));
            }
            // Actors take turns when something else in the scene has changed
            ExtentPlan& plan = mExtentPlans->plans[&object];
            const bool required
                = !plan.built || plan.childData != root->children.data() || plan.childCount != root->children.size();
            const bool turn = ((frame + (reinterpret_cast<uintptr_t>(&object) >> 6)) & 7) == 0;
            if (required || (plan.generation != generation && turn))
                buildPlan(plan, *root, generation);
            evaluatePlan(plan, mExtentPlans->matrices, box);
            if (!box.valid())
                return;

            // The bones and rigid parts with their matrices of this and of the last frame. They are only needed if
            // one of them has moved by itself, for everything else the matrix of the root is enough.
            std::vector<MovingPart> parts;
            bool partsMoved = false;
            if (isNear)
            {
                const std::vector<vsg::dmat4>& matrices = mExtentPlans->matrices;
                const size_t partTotal = plan.bones.size() + plan.parts.size();
                const bool history = plan.partWorldsFrame + 1 == frame && plan.partWorlds.size() == partTotal;
                plan.partWorlds.resize(partTotal);
                parts.reserve(partTotal);
                size_t k = 0;
                auto addPart = [&](int transform, const vsg::dsphere& sphere) {
                    const size_t slot = k++;
                    if (transform < 0 || static_cast<size_t>(transform) >= matrices.size() || !sphere.valid())
                        return;
                    const vsg::dmat4& local = matrices[transform];
                    const vsg::dmat4 currentWorld = current * local;
                    const vsg::dmat4 withRoot = previous * local; // if the part has only moved with the root
                    const vsg::dmat4 previousWorld = history ? plan.partWorlds[slot] : withRoot;
                    plan.partWorlds[slot] = currentWorld;
                    if (!(previousWorld == withRoot))
                        partsMoved = true;
                    parts.push_back({ currentWorld, previousWorld,
                        vsg::vec4(static_cast<float>(sphere.center.x), static_cast<float>(sphere.center.y),
                            static_cast<float>(sphere.center.z), static_cast<float>(sphere.radius)) });
                };
                for (const ExtentPlan::BoneEntry& bone : plan.bones)
                    addPart(bone.transform, bone.sphere);
                for (const ExtentPlan::PartEntry& part : plan.parts)
                    addPart(part.transform, *part.bound);
                plan.partWorldsFrame = frame;
            }
            if (!rootMoved && !partsMoved)
                return;
            if (!partsMoved)
                parts.clear(); // the root is enough
            box.min.x = std::max(box.min.x, -(side + reach) / scale.x);
            box.max.x = std::min(box.max.x, (side + reach) / scale.x);
            box.min.y = std::max(box.min.y, -(side + reach) / scale.y);
            box.max.y = std::min(box.max.y, (side + reach) / scale.y);
            box.min.z = std::max(box.min.z, 8.0 / scale.z);
            box.max.z = std::min(box.max.z, (std::max(height, 0.0) + reach) / scale.z);
            if (box.max.x <= box.min.x || box.max.y <= box.min.y || box.max.z <= box.min.z)
                return;
            out.push_back({ current, previous, vsg::vec3(box.min), vsg::vec3(box.max), std::move(parts) });
        };

        for (auto& [store, cell] : mActorCells)
            for (auto& [ptr, object] : cell.objects)
                if (object)
                    add(*object, ptr);
        if (extra)
            add(*extra, extraPtr);
        // Forget actors that are gone
        if ((frame & 63) == 0)
            for (auto it = mExtentPlans->plans.begin(); it != mExtentPlans->plans.end();)
                it = next.count(it->first) ? std::next(it) : mExtentPlans->plans.erase(it);
        mMovingPrevious.swap(next);
    }

    void Scene::setVisible(const MWWorld::Ptr& ptr, bool visible)
    {
        const bool actor = ptr.getClass().isActor();
        auto cell = getCell(ptr, actor);
        if (!cell)
            return;
        auto iter = cell->objects.find(ptr);
        if (iter == cell->objects.end())
            return;
        auto node = iter->second->node();
        for (auto& child : cell->group->children)
        {
            if (child.node == node)
            {
                child.mask = visible ? (actor ? vsg::MASK_ALL : objectMask(ptr)) : vsg::MASK_OFF;
                return;
            }
        }
    }

    MWWorld::Ptr Scene::getPtr(const vsg::Node* node)
    {
        auto p = getPtr(node, mActorCells);
        if (!p.isEmpty())
            return p;
        return getPtr(node, mObjectCells);
    }

    MWWorld::Ptr Scene::getPtr(const vsg::Node* node, CellMap& map)
    {
        for (auto& [cellstore, cell] : map)
        {
            for (auto& [p, o] : cell.objects)
            {
                if (o->transform() == node)
                    return p;
            }
        }
        return {};
    }

    void Scene::applyPoses()
    {
        finishUpdate();
        if (!MWAnim::Play::sAnyPosePending)
            return;
        MWAnim::Play::sAnyPosePending = false;
        for (auto* map : { &mActorCells, &mObjectCells })
            for (auto& [store, cell] : *map)
                for (auto& [ptr, object] : cell.objects)
                    object->applyPose();
    }

    void Scene::startUpdate(float dt)
    {
        finishUpdate();
        MWAnim::setRaySpheresCurrent(false);
        mUpdateThreads->waitIdle(); // threads that woke up too late to get anything to do

        mBatches.clear();
        const uint64_t generation = vsgUtil::sceneGeneration();
        auto addBatches = [this, generation](CellMap& map, uint32_t size) {
            for (auto& [cellstore, cell] : map)
            {
                const auto& list = cell.next(generation);
                const uint32_t count = static_cast<uint32_t>(list.size());
                for (uint32_t begin = 0; begin < count; begin += size)
                    mBatches.push_back({ &list, begin, std::min(count, begin + size), cell.actors });
            }
        };
        // Actors take much longer than other objects, so they come first and in smaller batches
        addBatches(mActorCells, 2);
        addBatches(mObjectCells, 32);
        mBatchDt = dt;
        mNextBatch.store(0, std::memory_order_relaxed);
        mFinishedBatches.store(0, std::memory_order_relaxed);
        MWAnim::Play::sAnyPosePending = false;

        std::vector<vsg::Operation*> operations;
        operations.reserve(mBatchRunners.size());
        for (auto& runner : mBatchRunners)
        {
            runner->skip.clear();
            operations.emplace_back(runner.get());
        }
        operations.pop_back();
        mUpdating = true;
        mUpdateThreads->add(operations.begin(), operations.end());
    }

    void Scene::finishUpdate()
    {
        if (!mUpdating)
            return;
        mUpdating = false;
        runBatches(*mBatchRunners.back());
        const size_t count = mBatches.size();
        for (size_t finished; (finished = mFinishedBatches.load(std::memory_order_acquire)) < count;)
            mFinishedBatches.wait(finished, std::memory_order_acquire);
        MWAnim::setRaySpheresCurrent(true);
    }

    void Scene::publish()
    {
        mActorGroup->publish();
        mObjectGroup->publish();
        for (auto* map : { &mActorCells, &mObjectCells })
        {
            for (auto& [store, cell] : *map)
                cell.group->publish();
        }
    }

    const StaticBatches::Cells& Scene::objectCells() const
    {
        return static_cast<const StaticBatches::Cells&>(*mObjectGroup);
    }

    void Scene::updateStaticBatches()
    {
        StaticBatches::beginUpdate();
        for (auto& runner : mBatchRunners)
        {
            for (const auto& root : runner->changed)
                StaticBatches::objectChanged(*root);
            runner->changed.clear();
        }
        const bool compiled = mPendingCompile.empty();
        for (auto& [store, cell] : mObjectCells)
            StaticBatches::update(static_cast<StaticBatches::Cell&>(*cell.group), compiled);
    }

    vsg::ref_ptr<vsgUtil::UpdateThreads> Scene::getUpdateThreads()
    {
        return mUpdateThreads;
    }

    // Compiling all new objects at once can take up to 90 ms after a cell change, so it's done in chunks with a
    // time limit per frame. An object doesn't get recorded until it's ready. After a loading screen everything is
    // compiled at once.
    void Scene::compileAllPending()
    {
        mCompileAllPending = true;
    }

    void Scene::compilePending()
    {
        const bool all = mCompileAllPending;
        mCompileAllPending = false;
        if (mPendingCompile.empty())
            return;
        const uint64_t recordFrame = Anim::sRecordFrame.load(std::memory_order_relaxed);
        std::unique_lock<std::recursive_mutex> lock;
        if (!all)
        {
            // The frame with the cell change has enough to do
            if (mPendingCompile.size() > sCompileLater && recordFrame == mPendingSince + 1)
                return;
            // Don't wait for another thread, the new objects can appear a frame later
            lock = context.compileContext->tryLock();
            if (!lock)
                return;
        }
        const auto start = std::chrono::steady_clock::now();
        size_t chunks = 0;
        size_t next = 0;
        while (next < mPendingCompile.size())
        {
            // Leave the rest for the next frames if the upload queue is full
            if (!all && chunks > 0 && vsgUtil::pendingUploadBytes() >= vsgUtil::sUploadBudget)
                break;
            const uint64_t pendingBefore = vsgUtil::pendingUploadBytes();
            auto batch = vsg::Objects::create();
            const size_t chunkEnd = all ? mPendingCompile.size() : std::min(mPendingCompile.size(), next + sCompileChunk);
            const auto chunkStart = std::chrono::steady_clock::now();
            for (; next < chunkEnd; ++next)
            {
                // It was removed from the scene while it was waiting, nobody else has a reference
                auto& node = mPendingCompile[next];
                if (node->referenceCount() > 1)
                    batch->children.emplace_back(node);
            }
            if (!batch->children.empty())
            {
                if (context.compileContext->compile(batch))
                {
                    for (auto& child : batch->children)
                        MWAnim::setRootCompiled(*static_cast<vsg::Node*>(child.get()), recordFrame);
                }
                else
                {
                    // Try them one by one and hide those that don't compile. They can't be removed, game mechanics
                    // may refer to them already.
                    for (auto& child : batch->children)
                    {
                        auto* node = static_cast<vsg::Node*>(child.get());
                        if (context.compileContext->compile(vsg::ref_ptr<vsg::Node>(node)))
                            MWAnim::setRootCompiled(*node, recordFrame);
                        else
                            hideUncompiled(node);
                    }
                }
            }
            ++chunks;
            if (!all)
            {
                const auto chunkTime = std::chrono::steady_clock::now() - chunkStart;
                const uint64_t pendingAdded = vsgUtil::pendingUploadBytes() - std::min(pendingBefore, vsgUtil::pendingUploadBytes());
                if (chunkTime > sCompileBudget || pendingAdded > vsgUtil::sUploadBudget / 2)
                    sCompileChunk = std::max(sCompileChunkMin, sCompileChunk / 2);
                else if (chunkTime < sCompileBudget / 4)
                    sCompileChunk = std::min(sCompileChunkMax, sCompileChunk * 2);
            }
            if (!all && std::chrono::steady_clock::now() - start >= sCompileBudget)
                break;
        }
        mPendingCompile.erase(mPendingCompile.begin(), mPendingCompile.begin() + static_cast<std::ptrdiff_t>(next));
    }

    void Scene::addPendingCompile(vsg::ref_ptr<vsg::Node> node)
    {
        MWAnim::setRootPendingCompile(*node);
        if (mPendingCompile.empty())
            mPendingSince = Anim::sRecordFrame.load(std::memory_order_relaxed);
        mPendingCompile.push_back(node);
    }

    void Scene::hideUncompiled(const vsg::Node* node)
    {
        for (auto* map : { &mActorCells, &mObjectCells })
        {
            for (auto& [store, cell] : *map)
            {
                bool hidden = false;
                for (auto& child : cell.group->children)
                {
                    if (child.node.get() == node)
                    {
                        child.mask = vsg::MASK_OFF;
                        hidden = true;
                    }
                }
                if (hidden)
                    cell.group->publish(); // this frame has a copy of the children already
            }
        }
    }
}
