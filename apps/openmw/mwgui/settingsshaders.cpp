// The Shaders tab of the settings window. It shows all .omwfx files of the "shaders" folder and the options
// of the selected one. The enabled effects are saved in [Post Processing] chain and are applied in that order,
// the options are saved as [Post Processing] Effect.Option.

#include "settingswindow.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <iomanip>
#include <locale>
#include <sstream>

#include <MyGUI_Button.h>
#include <MyGUI_EditBox.h>
#include <MyGUI_Gui.h>
#include <MyGUI_LanguageManager.h>
#include <MyGUI_ScrollBar.h>
#include <MyGUI_ScrollView.h>
#include <MyGUI_TextBox.h>

#include <components/files/conversion.hpp>
#include <components/fx/technique.hpp>
#include <components/misc/stringops.hpp>
#include <components/resource/resourcesystem.hpp>
#include <components/settings/settings.hpp>
#include <components/vfs/manager.hpp>

#include "../mwbase/environment.hpp"

namespace MWGui
{
    namespace
    {
        const std::string sCategory = "Post Processing";

        const VFS::Manager* vfs()
        {
            const Resource::ResourceSystem* resources = MWBase::Environment::get().getResourceSystem();
            return resources ? resources->getVFS() : nullptr;
        }

        std::string trim(const std::string& text)
        {
            const auto first = text.find_first_not_of(" \t\r\n");
            if (first == std::string::npos)
                return {};
            const auto last = text.find_last_not_of(" \t\r\n");
            return text.substr(first, last - first + 1);
        }

        std::vector<std::string> readChain()
        {
            std::vector<std::string> names;
            std::stringstream chain(Settings::Manager::getString("chain", sCategory));
            for (std::string name; std::getline(chain, name, ',');)
            {
                name = trim(name);
                if (!name.empty())
                    names.push_back(name);
            }
            return names;
        }

        bool inChain(const std::vector<std::string>& chain, const std::string& name)
        {
            return std::any_of(chain.begin(), chain.end(),
                [&](const std::string& entry) { return Misc::StringUtils::ciEqual(entry, name); });
        }

        // The file index is in lower case, but the settings should have the name that the player sees in the folder
        std::string realFileStem(const VFS::Manager& files, const std::string& path, const std::string& fallback)
        {
            const std::string archive = files.getArchive(path);
            if (archive.compare(0, 5, "DIR: ") != 0)
                return fallback;
            const auto slash = path.find('/');
            const std::string dirName = path.substr(0, slash);
            const std::string fileName = path.substr(slash + 1);
            auto name = [](const std::filesystem::path& file) {
                return Misc::StringUtils::lowerCase(Files::pathToUnicodeString(file));
            };
            try
            {
                for (const auto& dir : std::filesystem::directory_iterator(Files::pathFromUnicodeString(archive.substr(5))))
                {
                    if (!dir.is_directory() || name(dir.path().filename()) != dirName)
                        continue;
                    for (const auto& file : std::filesystem::directory_iterator(dir.path()))
                        if (name(file.path().filename()) == fileName)
                            return Files::pathToUnicodeString(file.path().stem());
                }
            }
            catch (const std::exception&)
            {
            }
            return fallback;
        }

        std::vector<std::string> findEffects(const VFS::Manager& files)
        {
            static const std::string prefix = "shaders/";
            static const std::string suffix = ".omwfx";
            std::vector<std::string> names;
            for (const auto& [path, file] : files.getIndex())
            {
                if (path.size() <= prefix.size() + suffix.size() || path.compare(0, prefix.size(), prefix) != 0
                    || path.compare(path.size() - suffix.size(), suffix.size(), suffix) != 0)
                    continue;
                const std::string stem = path.substr(prefix.size(), path.size() - prefix.size() - suffix.size());
                if (stem.find('/') != std::string::npos)
                    continue; // only the folder itself, without subfolders
                names.push_back(realFileStem(files, path, stem));
            }

            // Enabled effects first, in the order they are applied
            const std::vector<std::string> chain = readChain();
            auto getPosition = [&](const std::string& name) {
                return std::find_if(chain.begin(), chain.end(),
                    [&](const std::string& entry) { return Misc::StringUtils::ciEqual(entry, name); });
            };
            std::sort(names.begin(), names.end(), [&](const std::string& a, const std::string& b) {
                const auto positionA = getPosition(a), positionB = getPosition(b);
                if (positionA != positionB)
                    return positionA < positionB;
                return Misc::StringUtils::ciLess(a, b);
            });
            return names;
        }

        // Effects can have translated names: #{Context:Key}, see components/l10n
        std::string localize(const std::string& text)
        {
            if (text.compare(0, 2, "#{") != 0 || text.find(':') == std::string::npos)
                return text;
            return MyGUI::LanguageManager::getInstance().replaceTags(text);
        }

        void setTooltip(MyGUI::Widget* widget, const std::string& text)
        {
            widget->setUserString("ToolTipType", "Layout");
            widget->setUserString("ToolTipLayout", "TextToolTip");
            widget->setUserString("Caption_Text", text);
        }

        // How many digits the step needs: 2 for 0.25, 4 for 0.0125
        int decimalsFor(double step)
        {
            for (int decimals = 0; decimals < 5; ++decimals)
            {
                const double scaled = step * std::pow(10.0, decimals);
                if (std::abs(scaled - std::round(scaled)) < 1e-6 * std::max(1.0, scaled))
                    return decimals;
            }
            return 5;
        }

        std::string formatNumber(double value, int decimals)
        {
            std::ostringstream stream;
            stream.imbue(std::locale::classic());
            stream << std::fixed << std::setprecision(decimals) << value;
            std::string text = stream.str();
            if (text.find('.') != std::string::npos)
            {
                text.erase(text.find_last_not_of('0') + 1);
                if (!text.empty() && text.back() == '.')
                    text.pop_back();
            }
            if (text == "-0")
                text = "0";
            return text;
        }

        std::vector<double> parseNumbers(std::string text)
        {
            std::replace(text.begin(), text.end(), ',', ' ');
            std::istringstream stream(text);
            stream.imbue(std::locale::classic());
            std::vector<double> numbers;
            for (double value; stream >> value;)
                numbers.push_back(value);
            return numbers;
        }

        bool parseBool(const std::string& text, bool fallback)
        {
            const std::string value = Misc::StringUtils::lowerCase(trim(text));
            if (value == "true" || value == "1")
                return true;
            if (value == "false" || value == "0")
                return false;
            return fallback;
        }

        // Default value, written the same way as in settings.cfg
        std::string defaultString(const fx::Uniform& uniform)
        {
            return std::visit(
                [](auto&& value) -> std::string {
                    using T = typename std::decay_t<decltype(value)>::value_type;
                    if constexpr (std::is_same_v<T, bool>)
                        return value.defaultValue ? "true" : "false";
                    else if constexpr (std::is_same_v<T, int>)
                        return std::to_string(value.defaultValue);
                    else if constexpr (std::is_same_v<T, float>)
                        return formatNumber(value.defaultValue, 6);
                    else
                    {
                        std::string text;
                        for (float component : value.defaultValue)
                            text += (text.empty() ? "" : " ") + formatNumber(component, 6);
                        return text;
                    }
                },
                uniform.value);
        }

        // The value set by the player. The case of the effect name doesn't matter.
        const std::string* findSetting(const std::string& effect, const std::string& uniform, std::string& key)
        {
            const std::string prefix = effect + ".";
            for (const auto& [setting, value] : Settings::Manager::mUserSettings)
            {
                if (setting.first != sCategory || setting.second.size() != prefix.size() + uniform.size()
                    || Misc::StringUtils::ciCompareLen(setting.second, prefix, prefix.size()) != 0
                    || setting.second.compare(prefix.size(), std::string::npos, uniform) != 0)
                    continue;
                key = setting.second;
                return &value;
            }
            key = prefix + uniform;
            return nullptr;
        }

        std::string currentValue(const std::string& key, const std::string& fallback)
        {
            const auto found = Settings::Manager::mUserSettings.find({ sCategory, key });
            return found != Settings::Manager::mUserSettings.end() ? found->second : fallback;
        }

        double rowValue(double min, double max, double step, bool integer, size_t pos)
        {
            double value = std::min(max, min + static_cast<double>(pos) * step);
            return integer ? std::round(value) : value;
        }

        // Both boxes take all the visible part of the tab
        void fitShaderBoxes(MyGUI::ScrollView* list, MyGUI::ScrollView* settings)
        {
            MyGUI::Widget* listBox = list->getParent();
            MyGUI::Widget* settingsBox = settings->getParent();
            MyGUI::Widget* tab = listBox ? listBox->getParent() : nullptr;
            if (!tab || !settingsBox)
                return;
            int bottom = tab->getAbsoluteTop() + tab->getHeight();
            for (MyGUI::Widget* parent = tab->getParent(); parent; parent = parent->getParent())
                bottom = std::min(bottom, parent->getAbsoluteTop() + parent->getHeight());
            const int height = std::max(80, bottom - 6 - listBox->getAbsoluteTop());
            const int listWidth = std::clamp(tab->getWidth() * 2 / 5, 160, 240);
            listBox->setCoord(listBox->getLeft(), listBox->getTop(), listWidth, height);
            list->setCoord(4, 4, listWidth - 8, height - 8);
            const int settingsLeft = listBox->getLeft() + listWidth + 6;
            const int settingsWidth = std::max(120, tab->getWidth() - settingsLeft - 4);
            settingsBox->setCoord(settingsLeft, listBox->getTop(), settingsWidth, height);
            settings->setCoord(4, 4, settingsWidth - 8, height - 8);
        }

        void setCanvasHeight(MyGUI::ScrollView* view, int height)
        {
            view->setVisibleVScroll(false);
            view->setCanvasSize(view->getWidth(), std::max(height, view->getHeight()));
            view->setVisibleVScroll(true);
        }

        void clearChildren(MyGUI::Widget* widget)
        {
            while (widget->getChildCount())
                MyGUI::Gui::getInstance().destroyWidget(widget->getChildAt(0));
        }
    }

    void SettingsWindow::buildShaderList(bool rescan)
    {
        if (!mShaderList || !mShaderSettings)
            return;
        fitShaderBoxes(mShaderList, mShaderSettings);
        clearChildren(mShaderList);
        mShaderEffects.clear();
        const VFS::Manager* files = vfs();
        if (!files)
            return;

        // Looking through all game files takes a while, don't do that while the window is being resized
        if (rescan || !mShaderNamesValid)
        {
            mShaderNames = findEffects(*files);
            mShaderNamesValid = true;
            mShaderParsedName.clear();
        }
        const std::vector<std::string>& names = mShaderNames;
        const std::vector<std::string> chain = readChain();
        const bool selectedExists = std::any_of(names.begin(), names.end(),
            [&](const std::string& name) { return Misc::StringUtils::ciEqual(name, mShaderSelected); });
        if (!selectedExists)
        {
            mShaderSelected.clear();
            for (const std::string& name : names)
                if (inChain(chain, name))
                {
                    mShaderSelected = name;
                    break;
                }
            if (mShaderSelected.empty() && !names.empty())
                mShaderSelected = names.front();
        }

        const int width = std::max(80, mShaderList->getWidth() - 24);
        int toggleWidth = 0;
        int top = 0;
        auto measureToggle = [&toggleWidth](MyGUI::Button* toggle) {
            if (toggleWidth != 0)
                return;
            toggle->setCaptionWithReplacing("#{sOff}");
            toggleWidth = toggle->getTextSize().width;
            toggle->setCaptionWithReplacing("#{sOn}");
            toggleWidth = std::max(toggleWidth, toggle->getTextSize().width) + 20;
        };
        for (const std::string& name : names)
        {
            ShaderEffectRow row;
            row.mName = name;
            row.mToggle = mShaderList->createWidget<MyGUI::Button>(
                "MW_Button", MyGUI::IntCoord(0, top, 60, 22), MyGUI::Align::Left | MyGUI::Align::Top);
            measureToggle(row.mToggle);
            row.mToggle->setSize(toggleWidth, 22);
            row.mToggle->setCaptionWithReplacing(inChain(chain, name) ? "#{sOn}" : "#{sOff}");
            row.mToggle->eventMouseButtonClick += MyGUI::newDelegate(this, &SettingsWindow::onShaderToggled);
            row.mToggle->eventMouseWheel += MyGUI::newDelegate(this, &SettingsWindow::onShaderWheel);
            row.mLabel = mShaderList->createWidget<MyGUI::Button>("SandTextButton",
                MyGUI::IntCoord(toggleWidth + 6, top + 2, std::max(20, width - toggleWidth - 6), 18),
                MyGUI::Align::Left | MyGUI::Align::Top);
            row.mLabel->setCaption(name);
            row.mLabel->setStateSelected(Misc::StringUtils::ciEqual(name, mShaderSelected));
            if (row.mLabel->getTextSize().width > row.mLabel->getWidth())
                setTooltip(row.mLabel, MyGUI::TextIterator::toTagsString(name));
            row.mLabel->eventMouseButtonClick += MyGUI::newDelegate(this, &SettingsWindow::onShaderSelected);
            row.mLabel->eventMouseWheel += MyGUI::newDelegate(this, &SettingsWindow::onShaderWheel);
            mShaderEffects.push_back(row);
            top += 26;
        }

        setCanvasHeight(mShaderList, top);
        buildShaderSettings();
    }

    void SettingsWindow::buildShaderSettings()
    {
        if (!mShaderSettings)
            return;
        clearChildren(mShaderSettings);
        mShaderRows.clear();
        mShaderSettings->setViewOffset(MyGUI::IntPoint(0, 0));
        const VFS::Manager* files = vfs();
        if (!files)
            return;

        const int width = std::max(80, mShaderSettings->getWidth() - 24);
        int top = 0;
        // A message instead of the options, long lines are wrapped
        auto showMessage = [&](const std::string& message) {
            MyGUI::EditBox* text = mShaderSettings->createWidget<MyGUI::EditBox>(
                "SandText", MyGUI::IntCoord(0, 0, width, 200), MyGUI::Align::Left | MyGUI::Align::Top);
            text->setTextAlign(MyGUI::Align::Left | MyGUI::Align::Top);
            text->setEditMultiLine(true);
            text->setEditWordWrap(true);
            text->setEditStatic(true);
            text->setNeedMouseFocus(false);
            text->setOnlyText(message);
            setCanvasHeight(mShaderSettings, 200);
        };

        if (mShaderSelected.empty())
        {
            showMessage(localize("#{TES3MP:NoShaders}"));
            return;
        }

        if (mShaderParsedName != mShaderSelected)
        {
            mShaderParsed.reset();
            mShaderParseError.clear();
            try
            {
                const std::string path = "shaders/" + mShaderSelected + ".omwfx";
                auto stream = files->get(path);
                const std::string source{ std::istreambuf_iterator<char>(*stream), std::istreambuf_iterator<char>() };
                mShaderParsed = std::make_shared<fx::Technique>(fx::parseTechnique(mShaderSelected, source));
            }
            catch (const std::exception& e)
            {
                mShaderParseError = e.what();
            }
            mShaderParsedName = mShaderSelected;
        }
        if (!mShaderParsed)
        {
            showMessage(mShaderParseError);
            return;
        }
        const fx::Technique& technique = *mShaderParsed;
        if (!technique.description.empty())
            for (const ShaderEffectRow& row : mShaderEffects)
                if (Misc::StringUtils::ciEqual(row.mName, mShaderSelected))
                    setTooltip(row.mLabel,
                        MyGUI::TextIterator::toTagsString(row.mName) + "\n" + localize(technique.description));

        for (const fx::Uniform& uniform : technique.uniforms)
        {
            const bool array = std::visit([](auto&& value) { return value.arraySize > 0; }, uniform.value);
            if (array)
                continue; // can not be changed in the settings
            if (!uniform.header.empty())
            {
                if (top > 0)
                    top += 6;
                MyGUI::TextBox* header = mShaderSettings->createWidget<MyGUI::TextBox>("NormalText",
                    MyGUI::IntCoord(0, top, width, 18), MyGUI::Align::Left | MyGUI::Align::Top);
                header->setCaption(localize(uniform.header));
                header->setNeedMouseFocus(false);
                top += 22;
            }

            ShaderSettingRow base;
            base.mName = localize(uniform.displayName.empty() ? uniform.name : uniform.displayName);
            base.mDefault = defaultString(uniform);
            const std::string* own = findSetting(mShaderSelected, uniform.name, base.mKey);
            const std::string value = own ? *own : base.mDefault;
            auto addDescription = [&](MyGUI::Widget* label) {
                label->setNeedMouseFocus(!uniform.description.empty());
                if (uniform.description.empty())
                    return;
                setTooltip(label, localize(uniform.description));
                label->eventMouseWheel += MyGUI::newDelegate(this, &SettingsWindow::onShaderWheel);
            };

            // Switches and lists of choices are buttons
            auto addButton = [&](ShaderSettingRow row, const std::string& caption) {
                row.mButton = mShaderSettings->createWidget<MyGUI::Button>(
                    "MW_Button", MyGUI::IntCoord(0, top, 60, 22), MyGUI::Align::Left | MyGUI::Align::Top);
                int buttonWidth = 0;
                for (const auto& choice : row.mChoices)
                {
                    row.mButton->setCaptionWithReplacing(choice.first);
                    buttonWidth = std::max(buttonWidth, row.mButton->getTextSize().width);
                }
                row.mButton->setSize(std::min(buttonWidth + 20, width / 2), 22);
                row.mButton->setCaptionWithReplacing(caption);
                row.mButton->eventMouseButtonClick += MyGUI::newDelegate(this, &SettingsWindow::onShaderButtonClicked);
                row.mButton->eventMouseWheel += MyGUI::newDelegate(this, &SettingsWindow::onShaderWheel);
                const int left = row.mButton->getWidth() + 8;
                row.mLabel = mShaderSettings->createWidget<MyGUI::TextBox>("SandText",
                    MyGUI::IntCoord(left, top + 2, std::max(20, width - left), 18), MyGUI::Align::Left | MyGUI::Align::Top);
                row.mLabel->setCaption(row.mName);
                addDescription(row.mLabel);
                mShaderRows.push_back(row);
                top += 26;
            };
            // Numbers are sliders with the value in the label
            auto addSlider = [&](ShaderSettingRow row, double current) {
                const long positions = std::clamp(std::lround((row.mMax - row.mMin) / row.mStep), 1L, 100000L) + 1;
                const long position = std::clamp(std::lround((current - row.mMin) / row.mStep), 0L, positions - 1);
                row.mLabel = mShaderSettings->createWidget<MyGUI::TextBox>(
                    "SandText", MyGUI::IntCoord(0, top, width, 18), MyGUI::Align::Left | MyGUI::Align::Top);
                row.mLabel->setCaption(row.mName + " (" + formatNumber(current, row.mDecimals) + ")");
                addDescription(row.mLabel);
                row.mSlider = mShaderSettings->createWidget<MyGUI::ScrollBar>(
                    "MW_HScroll", MyGUI::IntCoord(0, top + 20, width, 18), MyGUI::Align::Left | MyGUI::Align::Top);
                row.mSlider->setScrollRange(static_cast<size_t>(positions));
                row.mSlider->setScrollPage(1);
                row.mSlider->setScrollWheelPage(0); // the wheel scrolls the list
                row.mSlider->setScrollPosition(static_cast<size_t>(position));
                row.mSlider->eventScrollChangePosition += MyGUI::newDelegate(this, &SettingsWindow::onShaderSliderChanged);
                row.mSlider->eventMouseWheel += MyGUI::newDelegate(this, &SettingsWindow::onShaderWheel);
                mShaderRows.push_back(row);
                top += 46;
            };

            std::visit(
                [&](auto&& uniformValue) {
                    using T = typename std::decay_t<decltype(uniformValue)>::value_type;
                    if constexpr (std::is_same_v<T, bool>)
                    {
                        ShaderSettingRow row = base;
                        row.mBool = true;
                        row.mChoices = { { "#{sOn}", "true" }, { "#{sOff}", "false" } };
                        addButton(row, parseBool(value, uniformValue.defaultValue) ? "#{sOn}" : "#{sOff}");
                    }
                    else if constexpr (std::is_same_v<T, int> || std::is_same_v<T, float>)
                    {
                        const std::vector<double> numbers = parseNumbers(value);
                        const double current
                            = numbers.empty() ? static_cast<double>(uniformValue.defaultValue) : numbers.front();
                        if (!uniformValue.choices.empty())
                        {
                            ShaderSettingRow row = base;
                            std::string caption;
                            for (const auto& [label, choice] : uniformValue.choices)
                            {
                                const std::string text = std::is_same_v<T, int>
                                    ? std::to_string(static_cast<long>(choice))
                                    : formatNumber(choice, 6);
                                row.mChoices.emplace_back(localize(label), text);
                                if (caption.empty() || std::abs(static_cast<double>(choice) - current) < 1e-6)
                                    caption = localize(label);
                            }
                            addButton(row, caption);
                            return;
                        }
                        ShaderSettingRow row = base;
                        row.mInteger = std::is_same_v<T, int>;
                        row.mMin = uniformValue.min;
                        row.mMax = uniformValue.max;
                        row.mStep = row.mInteger ? std::max(1.0, std::round(uniform.step)) : uniform.step;
                        if (!(row.mStep > 0.0) || !std::isfinite(row.mStep))
                            row.mStep = row.mInteger ? 1.0 : 0.01;
                        // No limits in the file, allow a hundred steps in both directions
                        const double defaultValue = static_cast<double>(uniformValue.defaultValue);
                        if (!std::isfinite(row.mMin) || row.mMin <= -1e30)
                            row.mMin = std::min(defaultValue, 0.0) - 100.0 * row.mStep;
                        if (!std::isfinite(row.mMax) || row.mMax >= 1e30)
                            row.mMax = std::max(defaultValue, 0.0) + 100.0 * row.mStep;
                        if (row.mMax < row.mMin)
                            std::swap(row.mMin, row.mMax);
                        row.mDecimals = row.mInteger ? 0 : decimalsFor(row.mStep);
                        addSlider(row, current);
                    }
                    else
                    {
                        // A slider for every component of a vector
                        const std::vector<double> numbers = parseNumbers(value);
                        static const char* sComponents[] = { "x", "y", "z", "w" };
                        for (size_t i = 0; i < uniformValue.defaultValue.size() && i < 4; ++i)
                        {
                            ShaderSettingRow row = base;
                            row.mName = base.mName + " " + sComponents[i];
                            row.mComponent = static_cast<int>(i);
                            row.mMin = uniformValue.min[i];
                            row.mMax = uniformValue.max[i];
                            row.mStep = uniform.step > 0.0 ? uniform.step : 0.01;
                            const double defaultValue = uniformValue.defaultValue[i];
                            if (!std::isfinite(row.mMin) || row.mMin <= -1e30)
                                row.mMin = std::min(defaultValue, 0.0) - 100.0 * row.mStep;
                            if (!std::isfinite(row.mMax) || row.mMax >= 1e30)
                                row.mMax = std::max(defaultValue, 0.0) + 100.0 * row.mStep;
                            row.mDecimals = decimalsFor(row.mStep);
                            addSlider(row, i < numbers.size() ? numbers[i] : defaultValue);
                        }
                    }
                },
                uniform.value);
        }

        if (!mShaderRows.empty())
        {
            top += 6;
            MyGUI::Button* reset = mShaderSettings->createWidget<MyGUI::Button>(
                "MW_Button", MyGUI::IntCoord(0, top, 60, 22), MyGUI::Align::Left | MyGUI::Align::Top);
            reset->setCaptionWithReplacing("#{TES3MP:ResetToDefaults}");
            reset->setSize(reset->getTextSize().width + 20, 22);
            reset->eventMouseButtonClick += MyGUI::newDelegate(this, &SettingsWindow::onShaderReset);
            reset->eventMouseWheel += MyGUI::newDelegate(this, &SettingsWindow::onShaderWheel);
            top += 26;
        }
        setCanvasHeight(mShaderSettings, top);
    }

    void SettingsWindow::onShaderToggled(MyGUI::Widget* sender)
    {
        for (ShaderEffectRow& row : mShaderEffects)
        {
            if (row.mToggle != sender)
                continue;
            std::vector<std::string> chain = readChain();
            const bool wasOn = inChain(chain, row.mName);
            if (wasOn)
                chain.erase(std::remove_if(chain.begin(), chain.end(),
                                [&](const std::string& name) { return Misc::StringUtils::ciEqual(name, row.mName); }),
                    chain.end());
            else
                chain.push_back(row.mName);
            std::string joined;
            for (const std::string& name : chain)
                joined += (joined.empty() ? "" : ", ") + name;
            Settings::Manager::setString("chain", sCategory, joined);
            row.mToggle->setCaptionWithReplacing(wasOn ? "#{sOff}" : "#{sOn}");
            apply();
            return;
        }
    }

    void SettingsWindow::onShaderSelected(MyGUI::Widget* sender)
    {
        for (const ShaderEffectRow& row : mShaderEffects)
        {
            if (row.mLabel == sender)
                mShaderSelected = row.mName;
        }
        for (const ShaderEffectRow& row : mShaderEffects)
            row.mLabel->setStateSelected(row.mName == mShaderSelected);
        buildShaderSettings();
    }

    void SettingsWindow::onShaderSliderChanged(MyGUI::ScrollBar* sender, size_t pos)
    {
        for (ShaderSettingRow& row : mShaderRows)
        {
            if (row.mSlider != sender)
                continue;
            const double value = rowValue(row.mMin, row.mMax, row.mStep, row.mInteger, pos);
            const std::string text = formatNumber(value, row.mDecimals);
            if (row.mComponent < 0)
                Settings::Manager::setString(row.mKey, sCategory, text);
            else
            {
                // The setting has all components in one line
                std::vector<double> numbers = parseNumbers(currentValue(row.mKey, row.mDefault));
                const std::vector<double> defaults = parseNumbers(row.mDefault);
                if (numbers.size() < defaults.size())
                    numbers.insert(numbers.end(), defaults.begin() + numbers.size(), defaults.end());
                if (static_cast<size_t>(row.mComponent) >= numbers.size())
                    numbers.resize(static_cast<size_t>(row.mComponent) + 1, 0.0);
                numbers[static_cast<size_t>(row.mComponent)] = value;
                std::string joined;
                for (size_t i = 0; i < numbers.size(); ++i)
                    joined += (i ? " " : "") + (i == static_cast<size_t>(row.mComponent) ? text : formatNumber(numbers[i], 6));
                Settings::Manager::setString(row.mKey, sCategory, joined);
            }
            row.mLabel->setCaption(row.mName + " (" + text + ")");
            apply();
            return;
        }
    }

    void SettingsWindow::onShaderButtonClicked(MyGUI::Widget* sender)
    {
        for (ShaderSettingRow& row : mShaderRows)
        {
            if (row.mButton != sender || row.mChoices.empty())
                continue;
            const std::string current = currentValue(row.mKey, row.mDefault);
            size_t index = 0;
            for (size_t i = 0; i < row.mChoices.size(); ++i)
            {
                bool same = false;
                if (row.mBool)
                    same = parseBool(current, parseBool(row.mDefault, false)) == parseBool(row.mChoices[i].second, false);
                else
                {
                    const std::vector<double> a = parseNumbers(current);
                    const std::vector<double> b = parseNumbers(row.mChoices[i].second);
                    same = !a.empty() && !b.empty() && std::abs(a.front() - b.front()) < 1e-6;
                }
                if (same)
                {
                    index = i;
                    break;
                }
            }
            const auto& next = row.mChoices[(index + 1) % row.mChoices.size()];
            Settings::Manager::setString(row.mKey, sCategory, next.second);
            row.mButton->setCaptionWithReplacing(next.first);
            apply();
            return;
        }
    }

    void SettingsWindow::onShaderReset(MyGUI::Widget* /*sender*/)
    {
        bool changed = false;
        for (const ShaderSettingRow& row : mShaderRows)
        {
            const auto found = Settings::Manager::mUserSettings.find({ sCategory, row.mKey });
            if (found == Settings::Manager::mUserSettings.end() || found->second == row.mDefault)
                continue;
            Settings::Manager::setString(row.mKey, sCategory, row.mDefault);
            changed = true;
        }
        buildShaderSettings();
        if (changed)
            apply();
    }

    void SettingsWindow::onShaderWheel(MyGUI::Widget* sender, int rel)
    {
        for (MyGUI::Widget* widget = sender; widget; widget = widget->getParent())
        {
            MyGUI::ScrollView* view = widget->castType<MyGUI::ScrollView>(false);
            if (!view)
                continue;
            const int hidden = std::max(0, view->getCanvasSize().height - view->getViewCoord().height);
            const int top = std::clamp(view->getViewOffset().top + static_cast<int>(rel * 0.3f), -hidden, 0);
            view->setViewOffset(MyGUI::IntPoint(0, top));
            return;
        }
    }
}
