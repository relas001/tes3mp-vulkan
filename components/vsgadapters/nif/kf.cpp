#include "kf.hpp"

#include <iostream>

#include <components/animation/controllermap.hpp>
#include <components/nifvsg/extra.hpp>

#include "anim.hpp"

namespace vsgAdapters
{
    vsg::ref_ptr<vsg::Object> kf::read(std::istream& stream, vsg::ref_ptr<const vsg::Options> options) const
    {
        if (!vsg::compatibleExtension(options.get(), ".kf"))
            return {};

        std::string filename;
        options->getValue("filename", filename);

        try
        {
            NifVsg::NIFFile nifFile({});
            NifVsg::Reader reader(nifFile);
            // The reader wants a stream of its own
            reader.parse(Files::IStreamPtr(new std::istream(stream.rdbuf())));
            NifVsg::FileView nif (nifFile);

            auto controllers = vsg::ref_ptr{ new Anim::ControllerMap };
            for (size_t i = 0; i < nif.numRoots(); ++i)
            {
                const auto root = nif.getRoot(i);
                if (root && root->recType == NifVsg::RC_NiSequenceStreamHelper)
                {
                    auto seq = static_cast<const NifVsg::NiSequenceStreamHelper&>(*root);
                    NifVsg::ExtraPtr extra = seq.mExtra;
                    if (extra.empty() || extra->recType != NifVsg::RC_NiTextKeyExtraData)
                    {
                        std::cerr << filename << " has no text keys" << std::endl;
                        continue;
                    }
                    controllers->tags = handleTextKeys(static_cast<const NifVsg::NiTextKeyExtraData&>(*extra.getPtr()));

                    extra = extra->mNext;
                    auto ctrl = seq.mController;
                    for (; !extra.empty() && !ctrl.empty();
                         (extra = extra->mNext), (ctrl = ctrl->mNext))
                    {
                        if (extra->recType != NifVsg::RC_NiStringExtraData
                            || ctrl->recType != NifVsg::RC_NiKeyframeController)
                            continue;
                        auto keyctrl
                            = handleKeyframeController(static_cast<const NifVsg::NiKeyframeController&>(*ctrl.getPtr()));
                        if (!keyctrl)
                            continue;
                        auto& strdata = static_cast<const NifVsg::NiStringExtraData&>(*extra.getPtr());
                        controllers->map.emplace(strdata.mData, std::move(keyctrl));
                    }
                }
            }
            return controllers;
        }
        catch (std::exception& e)
        {
            std::cerr << "!kf::read(" << filename << "): " << e.what() << std::endl;
            return {};
        }
    }

    bool kf::getFeatures(Features& features) const
    {
        features.extensionFeatureMap[".kf"] = READ_ISTREAM;
        return true;
    }
}
