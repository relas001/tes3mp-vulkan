#ifndef MWGUI_SETTINGS_H
#define MWGUI_SETTINGS_H

#include <memory>

#include "windowbase.hpp"

namespace fx
{
    struct Technique;
}

namespace MWGui
{
    class SettingsWindow : public WindowBase
    {
        public:
            SettingsWindow();

            void onOpen() override;

            void updateControlsBox();

            void onResChange(int, int) override { center(); }

    protected:
            MyGUI::TabControl* mSettingsTab;
            MyGUI::Button* mOkButton;

            // graphics
            MyGUI::ListBox* mResolutionList;
            MyGUI::Button* mFullscreenButton;
            MyGUI::Button* mWindowBorderButton;
            MyGUI::ComboBox* mTextureFilteringButton;
            MyGUI::ComboBox* mAntialiasingButton;
            MyGUI::Widget* mAnisotropyBox;

            MyGUI::ComboBox* mWaterTextureSize;
            MyGUI::ComboBox* mWaterReflectionDetail;

            MyGUI::ComboBox* mShadowMapCount;
            MyGUI::ComboBox* mShadowResolution;

            MyGUI::ComboBox* mMaxLights;
            MyGUI::Button* mLightsResetButton;

            // controls
            MyGUI::ScrollView* mControlsBox;
            MyGUI::Button* mResetControlsButton;
            MyGUI::Button* mKeyboardSwitch;
            MyGUI::Button* mControllerSwitch;
            bool mKeyboardMode; //if true, setting up the keyboard. Otherwise, it's controller

            // The Shaders tab, see settingsshaders.cpp
            struct ShaderEffectRow
            {
                std::string mName; // file name without .omwfx
                MyGUI::Button* mToggle = nullptr;
                MyGUI::Button* mLabel = nullptr;
            };
            struct ShaderSettingRow
            {
                std::string mKey; // Effect.Option
                std::string mName;
                std::string mDefault; // from the effect file, written as in settings.cfg
                int mComponent = -1; // for vectors, one row per component
                bool mBool = false;
                bool mInteger = false;
                double mMin = 0.0;
                double mMax = 0.0;
                double mStep = 1.0;
                int mDecimals = 0;
                std::vector<std::pair<std::string, std::string>> mChoices; // caption and value
                MyGUI::TextBox* mLabel = nullptr;
                MyGUI::ScrollBar* mSlider = nullptr;
                MyGUI::Button* mButton = nullptr;
            };
            MyGUI::ScrollView* mShaderList = nullptr;
            MyGUI::ScrollView* mShaderSettings = nullptr;
            std::vector<ShaderEffectRow> mShaderEffects;
            std::vector<ShaderSettingRow> mShaderRows;
            std::string mShaderSelected;
            bool mShaderListOutdated = false; // the window was resized while the tab was hidden
            std::vector<std::string> mShaderNames;
            bool mShaderNamesValid = false;
            std::string mShaderParsedName; // which effect mShaderParsed is, empty to read the file again
            std::shared_ptr<fx::Technique> mShaderParsed;
            std::string mShaderParseError;

            /// @param rescan Look for the effect files again
            void buildShaderList(bool rescan = true);
            void buildShaderSettings();
            void onShaderToggled(MyGUI::Widget* sender);
            void onShaderSelected(MyGUI::Widget* sender);
            void onShaderSliderChanged(MyGUI::ScrollBar* sender, size_t pos);
            void onShaderButtonClicked(MyGUI::Widget* sender);
            void onShaderReset(MyGUI::Widget* sender);
            void onShaderWheel(MyGUI::Widget* sender, int rel);

            void onTabChanged(MyGUI::TabControl* _sender, size_t index);
            void onOkButtonClicked(MyGUI::Widget* _sender);
            void onTextureFilteringChanged(MyGUI::ComboBox* _sender, size_t pos);
            void onAntialiasingChanged(MyGUI::ComboBox* _sender, size_t pos);
            void onSliderChangePosition(MyGUI::ScrollBar* scroller, size_t pos);
            void onButtonToggled(MyGUI::Widget* _sender);
            void onResolutionSelected(MyGUI::ListBox* _sender, size_t index);
            void onResolutionAccept();
            void onResolutionCancel();
            void highlightCurrentResolution();

            void onWaterTextureSizeChanged(MyGUI::ComboBox* _sender, size_t pos);
            void onWaterReflectionDetailChanged(MyGUI::ComboBox* _sender, size_t pos);

            void onShadowMapCountChanged(MyGUI::ComboBox* _sender, size_t pos);
            void onShadowResolutionChanged(MyGUI::ComboBox* _sender, size_t pos);

            void onLightsResetButtonClicked(MyGUI::Widget* _sender);
            void onMaxLightsChanged(MyGUI::ComboBox* _sender, size_t pos);

            void onRebindAction(MyGUI::Widget* _sender);
            void onInputTabMouseWheel(MyGUI::Widget* _sender, int _rel);
            void onResetDefaultBindings(MyGUI::Widget* _sender);
            void onResetDefaultBindingsAccept ();
            void onKeyboardSwitchClicked(MyGUI::Widget* _sender);
            void onControllerSwitchClicked(MyGUI::Widget* _sender);

            void onWindowResize(MyGUI::Window* _sender);

            void apply();

            void configureWidgets(MyGUI::Widget* widget, bool init);
            void updateSliderLabel(MyGUI::ScrollBar* scroller, const std::string& value);

            void layoutControlsBox();
        
        private:
            void resetScrollbars();
    };
}

#endif
