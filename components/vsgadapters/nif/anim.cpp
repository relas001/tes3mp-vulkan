#include "anim.hpp"

#include <components/animation/path.hpp>
#include <components/animation/roll.hpp>
#include <components/animation/rotate.hpp>
#include <components/animation/tags.hpp>
#include <components/animation/transformcontroller.hpp>

#include <components/misc/stringops.hpp>

namespace vsgAdapters
{
    Anim::channel_ptr<vsg::quat> handleXYZChannels(const NifVsg::NiKeyframeController& keyctrl)
    {
        const auto& data = *keyctrl.mData.getPtr();
        // The axis order in the file is ignored, as in OpenMW 0.47
        auto xr = handleKeyframes<float>(keyctrl, data.mXRotations);
        auto yr = handleKeyframes<float>(keyctrl, data.mYRotations);
        auto zr = handleKeyframes<float>(keyctrl, data.mZRotations);
        if (!xr && !yr && !zr)
            return {};
        std::vector<Anim::Rotate::AngleAxis> rotations
            = { { xr, { 1.f, 0.f, 0.f } }, { yr, { 0.f, 1.f, 0.f } }, { zr, { 0.f, 0.f, 1.f } } };
        auto rotate = Anim::make_channel<Anim::Rotate>();
        for (auto& [channel, axis] : rotations)
        {
            if (channel)
                rotate->rotations.emplace_back(channel, axis);
        }
        return rotate;
    }

    void convertTrafo(Anim::Transform& trans, const NifVsg::NiTransform& trafo)
    {
        trans.translation = toVsg(trafo.mTranslation);
        trans.setScale(trafo.mScale);
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j)
                trans.rotation(j, i) = trafo.mRotation.mValues[i][j]; //[j][i];
    }

    vsg::ref_ptr<Anim::Tags> handleTextKeys(const NifVsg::NiTextKeyExtraData& keys)
    {
        auto tags = vsg::ref_ptr{ new Anim::Tags };
        for (size_t i = 0; i < keys.mList.size(); i++)
        {
            std::vector<std::string> results;
            Misc::StringUtils::split(keys.mList[i].mText, results, "\r\n");
            for (std::string& result : results)
            {
                Misc::StringUtils::trim(result);
                Misc::StringUtils::lowerCaseInPlace(result);
                if (!result.empty())
                    tags->emplace(keys.mList[i].mTime, std::move(result));
            }
        }
        return tags;
    }

    vsg::ref_ptr<Anim::TransformController> handleKeyframeController(const NifVsg::NiKeyframeController& keyctrl)
    {
        if (keyctrl.mData.empty())
            return {};
        auto ctrl = Anim::TransformController::create();
        ctrl->scale = handleKeyframes<float>(keyctrl, keyctrl.mData->mScales);
        ctrl->translate = handleKeyframes<vsg::vec3>(keyctrl, keyctrl.mData->mTranslations);
        ctrl->rotate = handleKeyframes<vsg::quat>(keyctrl, keyctrl.mData->mRotations);
        if (!ctrl->rotate)
            ctrl->rotate = handleXYZChannels(keyctrl);
        return ctrl;
    }

    vsg::ref_ptr<Anim::TransformController> handlePathController(const NifVsg::NiPathController& pathctrl)
    {
        if (pathctrl.mPathData.empty() || pathctrl.mPercentData.empty())
            return {};
        auto ctrl = Anim::TransformController::create();
        auto path = Anim::make_channel<Anim::Path>();
        path->path = handleKeyframes<vsg::vec3>(pathctrl, pathctrl.mPathData->mKeyList, { vsg::vec3() });
        path->percent = handleKeyframes<float>(pathctrl, pathctrl.mPercentData->mKeyList, { 0.f });
        ctrl->translate = path;
        return ctrl;
    }

    vsg::ref_ptr<Anim::Roll> handleRollController(const NifVsg::NiRollController& rollctrl)
    {
        if (rollctrl.mData.empty())
            return {};
        auto ctrl = Anim::Roll::create();
        // Note: in original game rotation speed is framerate-dependent
        // For now consider controller's current value as an angular speed in radians per 1/60 seconds.
        struct Multiply : public Anim::Channel<float>
        {
            Anim::channel_ptr<float> lhs;
            float rhs{};
            float value(float time) const
            {
                return lhs->value(time) * rhs;
            }
        };
        auto mult = Anim::make_channel<Multiply>();
        mult->lhs = handleKeyframes<float>(rollctrl, rollctrl.mData->mKeyList);
        mult->rhs = 60.f;
        ctrl->speed = mult;
        return ctrl;
    }

    bool hasTransformController(const NifVsg::NiAVObject& node)
    {
        bool hasTransformCtrl = false;
        callActiveControllers(node.mController, [&hasTransformCtrl](auto& ctrl) {
            if (ctrl.recType == NifVsg::RC_NiKeyframeController || ctrl.recType == NifVsg::RC_NiPathController || ctrl.recType == NifVsg::RC_NiRollController)
                hasTransformCtrl = true;
        });
        return hasTransformCtrl;
    }
}
