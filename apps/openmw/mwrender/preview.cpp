#include "preview.hpp"

#include <iostream>
#include <typeinfo>

#include <vsg/commands/PipelineBarrier.h>
#include <vsg/app/Camera.h>
#include <vsg/app/View.h>
#include <vsg/io/Options.h>
#include <vsg/nodes/Switch.h>
#include <vsg/state/DynamicState.h>
#include <vsg/utils/LineSegmentIntersector.h>

#include <components/animation/transform.hpp>
#include <components/fallback/fallback.hpp>
#include <components/mwanimation/groups.hpp>
#include <components/mwanimation/play.hpp>
#include <components/pipeline/override.hpp>
#include <components/render/rendertexture.hpp>
#include <components/resource/resourcesystem.hpp>
#include <components/view/collectlights.hpp>
#include <components/view/defaultstate.hpp>
#include <components/view/descriptors.hpp>
#include <components/view/scene.hpp>
#include <components/vsgadapters/osgcompat.hpp>
#include <components/vsgutil/computetransform.hpp>
#include <components/vsgutil/nullbin.hpp>
#include <components/vsgutil/sharedview.hpp>
#include <components/vsgutil/compilecontext.hpp>

#include "../mwmechanics/weapontype.hpp"
#include "../mwworld/class.hpp"
#include "../mwworld/inventorystore.hpp"

#include "animcontext.hpp"
#include "bin.hpp"
#include "env.hpp"
#include "mask.hpp"
#include "npc.hpp"
#include "sheath.hpp"

namespace
{
    void pipelineOptions(Pipeline::Options& o)
    {
        if (!o.blend)
        {
            o.opaqueAlpha = true;
            return;
        }
        // I *think* (based on some by-hand maths) that the RGB and dest alpha factors are unchanged, and only dest
        // determines source alpha factor
        if (o.dstBlendFactor == VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA)
            o.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        else if (o.dstBlendFactor == VK_BLEND_FACTOR_ONE)
            o.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
    }

    // Set up alpha blending mode to avoid issues caused by transparent objects writing onto the alpha value of the FBO
    // This makes the RTT have premultiplied alpha, though, so the source blend factor must be GL_ONE when it's applied
    vsg::ref_ptr<vsg::Options> premultAlphaOptions(const vsg::Options& inOptions)
    {
        auto options = vsg::Options::create(inOptions);
        auto override_ = vsg::ref_ptr{ new Pipeline::Override };
        override_->pipelineOptions = pipelineOptions;
        override_->composite(*options);
        return options;
    }
}
namespace MWRender
{
    Preview::Preview(
        vsg::Context& ctx, VkSampleCountFlagBits samples, const MWAnim::Context& in_animContext, Resource::ResourceSystem* resourceSystem)
    {
        mContext = std::make_unique<MWAnim::Context>(
            animContext(resourceSystem, in_animContext.compileContext, premultAlphaOptions(*in_animContext.nodeOptions)));
        VkExtent2D extent{ textureWidth, textureHeight };
        constexpr float fovY = 12.3f;
        constexpr float zNear = 4.0f;
        constexpr float zFar = 10000.f;
        mPerspective = vsg::Perspective::create(
            fovY, static_cast<double>(textureWidth) / static_cast<double>(textureHeight), zNear, zFar);
        mLookAt = vsg::LookAt::create();
        camera = vsg::Camera::create(mPerspective, mLookAt, vsg::ViewportState::create(extent));

        auto collectLights = vsg::ref_ptr{ new View::CollectLights(1) };
        mSceneData = std::make_unique<View::Scene>();
        vsg::Descriptors descriptors = View::createLightingDescriptors(collectLights->data(), false);
        descriptors.emplace_back(readEnv(resourceSystem->textureOptions));
        descriptors.emplace_back(View::dummyShadowMap());
        descriptors.emplace_back(View::dummyShadowSampler());
        descriptors.emplace_back(mSceneData->descriptor());

        mSceneGraph = View::createDefaultState(View::createViewDescriptorSet(descriptors));

        float azimuth = vsg::radians(Fallback::Map::getFloat("Inventory_DirectionalRotationX"));
        float altitude = vsg::radians(Fallback::Map::getFloat("Inventory_DirectionalRotationY"));
        mLightPos
            = { -std::cos(azimuth) * std::sin(altitude), std::sin(azimuth) * std::sin(altitude), std::cos(altitude) };

        mView = vsgUtil::createSharedView(camera, mSceneGraph);
        mView->viewDependentState = collectLights;
        mView->mask = ~Mask_GUI;
        mView->bins = {
            vsg::Bin::create(Bin_DepthSorted, vsg::Bin::DESCENDING),
            vsgUtil::NullBin::create(Bin_Compute)
        };

        auto& sceneData = mSceneData->value();
        sceneData.lightDiffuse = vsg::vec4(Fallback::Map::getFloat("Inventory_DirectionalDiffuseR"),
            Fallback::Map::getFloat("Inventory_DirectionalDiffuseG"),
            Fallback::Map::getFloat("Inventory_DirectionalDiffuseB"), 1 );
        sceneData.ambient = vsg::vec4(Fallback::Map::getFloat("Inventory_DirectionalAmbientR"),
            Fallback::Map::getFloat("Inventory_DirectionalAmbientG"),
            Fallback::Map::getFloat("Inventory_DirectionalAmbientB"), 1 );

        vsg::ref_ptr<vsg::RenderGraph> renderGraph;
        std::tie(renderGraph, mTexture) = Render::createRenderTexture(ctx, samples, extent);
        renderGraph->setClearValues(VkClearColorValue{ { 0, 0, 0, 0 } });
        renderGraph->children = { mView };

        auto preBarrier = vsg::PipelineBarrier::create(
            VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0,
            vsg::MemoryBarrier::create(0, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT));
        auto postBarrier = vsg::PipelineBarrier::create(
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
            VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0,
            vsg::ImageMemoryBarrier::create(VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, mTexture->image,
                VkImageSubresourceRange{ VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 }));

        auto group = vsg::Group::create();
        group->children = { preBarrier, renderGraph, postBarrier };

        mNode = vsg::Switch::create();
        mNode->children = { { false, group } };
    }

    Preview::~Preview()
    {
        npc.reset(); // still needs mContext
    }

    void Preview::compile()
    {
        if (npc->context().compileContext->compile(npc->node()))
            mSceneGraph->children = { npc->node() };
        else
            mSceneGraph->children.clear();
    }

    void Preview::rebuild(const MWWorld::Ptr& character, bool headOnly)
    {
        try
        {
            npc = std::make_unique<MWRender::Npc>(
                *mContext, character, headOnly ? Npc::ViewMode::HeadOnly : Npc::ViewMode::Normal);
            // The weapon is in the hand, so the scabbard is empty
            npc->show(MWAnim::Wielding::Wield::Weapon, true);
            npc->show(MWAnim::Wielding::Wield::Ammo, isLoadedCrossbow(character.getClass().getInventoryStore(character)));
            npc->updateHolstered(MWAnim::Wielding::Wield::Weapon);
            compile();
        }
        catch (std::exception& e)
        {
            npc.reset();
            std::cerr << "!Preview::rebuild(" << e.what() << ")" << std::endl;
        }
    }

    void Preview::setViewport(uint32_t w, uint32_t h, double aspect)
    {
        w = std::min(textureWidth, w);
        h = std::min(textureHeight, h);
        camera->viewportState->set(0, 0, w, h);
        // The inventory and the race window share one render target here, so the caller passes the aspect ratio
        // that 0.47 used
        mPerspective->aspectRatio = aspect > 0.0 ? aspect : static_cast<double>(w) / static_cast<double>(h);
        redraw();
    }

    void Preview::animate()
    {
        if (npc)
        {
            npc->animation->runAnimation(0);
            // Nobody handles the text keys of this model, don't let them pile up
            npc->animation->encounteredTags.clear();
            npc->update(0);
        }
    }

    void Preview::redraw()
    {
        if (npc && !mNeedRedraw)
            mNeedRedraw = true;
    }

    void Preview::onFrame()
    {
        mNode->setAllChildren(mNeedRedraw);
        mNeedRedraw = false;
    }

    void Preview::updateViewMatrix(const vsg::dvec3& eye, const vsg::dvec3& center)
    {
        *mLookAt = vsg::LookAt(eye, center, vsg::dvec3{ 0, 0, 1 });
        mSceneData->value().invView = vsg::mat4(vsg::inverse_4x3(mLookAt->transform()));
        mSceneData->setLightPosition(mLightPos, mSceneData->value().invView);
    }

    vsg::ImageView* Preview::getTexture()
    {
        return mTexture;
    }

    Inventory::Inventory(Preview* p)
        : preview(p)
    {
    }

    void Inventory::update()
    {
        auto& npc = preview->npc;
        if (!npc)
            return;
        npc->updateEquipment();

        auto& animation = npc->animation;

        auto ptr = npc->getPtr();
        auto& inv = ptr.getClass().getInventoryStore(ptr);
        auto iter = inv.getSlot(MWWorld::InventoryStore::Slot_CarriedRight);
        std::string groupname = "inventoryhandtohand";
        bool showCarriedLeft = true;
        if (iter != inv.end())
        {
            groupname = "inventoryweapononehand";
            if (iter->getTypeName() == typeid(ESM::Weapon).name())
            {
                MWWorld::LiveCellRef<ESM::Weapon>* ref = iter->get<ESM::Weapon>();
                int type = ref->mBase->mData.mType;
                const ESM::WeaponType* weaponInfo = MWMechanics::getWeaponType(type);
                showCarriedLeft = !(weaponInfo->mFlags & ESM::WeaponType::TwoHanded);

                std::string inventoryGroup = weaponInfo->mLongGroup;
                inventoryGroup = "inventory" + inventoryGroup;

                // We still should use one-handed animation as fallback
                if (animation->hasAnimation(inventoryGroup))
                    groupname = inventoryGroup;
                else
                {
                    static const std::string oneHandFallback
                        = "inventory" + MWMechanics::getWeaponType(ESM::Weapon::LongBladeOneHand)->mLongGroup;
                    static const std::string twoHandFallback
                        = "inventory" + MWMechanics::getWeaponType(ESM::Weapon::LongBladeTwoHand)->mLongGroup;

                    // For real two-handed melee weapons use 2h swords animations as fallback, otherwise use the 1h ones
                    if (weaponInfo->mFlags & ESM::WeaponType::TwoHanded
                        && weaponInfo->mWeaponClass == ESM::WeaponType::Melee)
                        groupname = twoHandFallback;
                    else
                        groupname = oneHandFallback;
                }
            }
        }

        // A shield is either on the arm or on the back
        const bool carriedLeftChanged = npc->isShown(MWAnim::Wielding::Wield::CarriedLeft) != showCarriedLeft;
        npc->show(MWAnim::Wielding::Wield::CarriedLeft, showCarriedLeft);
        if (carriedLeftChanged)
            npc->updateHolstered(MWAnim::Wielding::Wield::CarriedLeft);

        animation->play(groupname, 1, MWAnim::BlendMask_All, false, 1.0f, "start", "stop", 0.0f, 0);

        auto torch = inv.getSlot(MWWorld::InventoryStore::Slot_CarriedLeft);
        if (torch != inv.end() && torch->getTypeName() == typeid(ESM::Light).name() && showCarriedLeft)
        {
            if (!animation->getInfo("torch"))
                animation->play("torch", 2, MWAnim::BlendMask_LeftArm, false, 1.0f, "start", "stop", 0.0f, ~0ul, true);
        }
        else if (animation->getInfo("torch"))
            animation->disable("torch");
        preview->animate();
        preview->redraw();
    }

    int Inventory::getSlotSelected(int posX, int posY)
    {
        if (auto& npc = preview->npc)
        {
            auto intersector = vsg::LineSegmentIntersector(*preview->camera, posX, posY);
            npc->node()->accept(intersector);
            auto intersections = intersector.intersections;
            std::sort(
                intersections.begin(), intersections.end(),
                [](auto& lhs, auto& rhs) -> auto{ return lhs->ratio < rhs->ratio; });
            for (auto& intersection : intersections)
            {
                return npc->getSlot(intersection->nodePath);
            }
        }
        return -1;
    }

    void Inventory::rebuild(const MWWorld::Ptr& ptr)
    {
        auto p = MWWorld::Ptr(ptr.getBase(), nullptr);
        preview->rebuild(p);
        osg::Vec3f scale(1.f, 1.f, 1.f);
        p.getClass().adjustScale(p, scale, true);
        if (preview->npc)
            preview->npc->transform()->scale = toVsg(scale);

        vsg::vec3 position{ 0, 700, 71 };
        vsg::vec3 lookAt{ 0, 0, 71 };
        preview->updateViewMatrix(vsg::dvec3(position * scale.z()), vsg::dvec3(lookAt * scale.z()));
    }

    RaceSelection::RaceSelection(Preview* p)
        : mRef(&mBase)
        , mPitchRadians(vsg::radians(6.f))
        , preview(p)
    {
    }

    // 0.47 moved the camera to the head every frame. Here it has to be done whenever the model changes.
    void RaceSelection::updateCamera()
    {
        if (!preview->npc)
            return;
        auto head = preview->npc->getHead();
        if (!head)
            return;
        auto headPos = vsgUtil::computePosition(preview->npc->worldTransform(*head));
        const vsg::vec3 positionOffset{ 0, 125, 8 };
        const vsg::vec3 centerOffset{ 0, 0, 8 };
        preview->updateViewMatrix(vsg::dvec3(headPos + positionOffset), vsg::dvec3(headPos + centerOffset));
    }

    void RaceSelection::setAngle(float angleRadians)
    {
        mAngleRadians = angleRadians;
        if (preview->npc)
            preview->npc->transform()->setAttitude(
                vsg::quat(mPitchRadians, { 1, 0, 0 }) * vsg::quat(angleRadians, { 0, 0, 1 }));
        updateCamera();
        preview->redraw();
    }

    void RaceSelection::setPrototype(const ESM::NPC& proto)
    {
        mBase = proto;

        preview->rebuild(MWWorld::Ptr(&mRef, nullptr), true);

        if (auto& npc = preview->npc)
        {
            npc->animation->play("idle", 1, MWAnim::BlendMask_All, false, 1.0f, "start", "stop", 0.0f, 0);
            preview->animate();
            setAngle(mAngleRadians);
        }
    }
}
