#ifndef OPENMW_COMPONENTS_MYGUIPLATFORM_ADDITIVELAYER
#define OPENMW_COMPONENTS_MYGUIPLATFORM_ADDITIVELAYER

#include <MyGUI_OverlappedLayer.h>

namespace osgMyGUI
{

    /// @brief A Layer rendering with additive blend mode.
    class AdditiveLayer final : public MyGUI::OverlappedLayer
    {
    public:
        MYGUI_RTTI_DERIVED( AdditiveLayer )

        AdditiveLayer();
        ~AdditiveLayer() override;

        void renderToTarget(MyGUI::IRenderTarget* _target, bool _update) override;
    };

}

#endif
