/*
 * Xournal++
 *
 * Settings Dialog
 *
 * @author Xournal++ Team
 * https://github.com/xournalpp/xournalpp
 *
 * @license GNU GPLv2 or later
 */

#pragma once

#include <functional>
#include <optional>  // for optional
#include <string>  // for string
#include <vector>  // for vector

#include <gtk/gtk.h>  // for GtkWidget, GtkWindow

#include "audio/DeviceInfo.h"                    // for DeviceInfo
#include "control/tools/StrokeStabilizerEnum.h"  // for AveragingMethod, Pre...
#include "gui/Builder.h"
#include "util/raii/GtkWindowUPtr.h"

#include "ButtonConfigGui.h"
#include "LanguageConfigGui.h"
#include "LatexSettingsPanel.h"
#include "SettingsDialogPaletteTab.h"
#include "config-features.h"  // for ENABLE_AUDIO
#include "filesystem.h"       // for path

class Control;
class Settings;
class DeviceTestingArea;

struct Palette;

class SettingsDialog {
public:
    SettingsDialog(GladeSearchpath* gladeSearchPath, Settings* settings, Control* control,
                   const std::vector<fs::path>& paletteDirectories, std::function<void()> callback);
    ~SettingsDialog();

    inline GtkWindow* getWindow() const { return window.get(); }

private:
    void save();
    void setDpi(int dpi);

    /**
     * Set active regions
     */
    void enableWithCheckbox(const std::string& checkbox, const std::string& widget);
    void disableWithCheckbox(const std::string& checkbox, const std::string& widget);
    void enableWithEnabledCheckbox(const std::string& checkbox, const std::string& widget);

    /*
     * Listeners for changes to settings.
     */
    void customHandRecognitionToggled();
    void customStylusIconTypeChanged();

    /**
     * Update whether options can be selected, tooltips, etc. for
     * pressure sensitivity options (e.g. pressure multiplier).
     */
    void updatePressureSensitivityOptions();

private:
    void load();
    void loadCheckbox(const char* name, bool value);
    bool getCheckbox(const char* name);

    void loadSlider(const char* name, double value);
    double getSlider(const char* name);

    /// Patch 10.10.2: generic helpers for a plain GtkEntry holding a floating-point value, following
    /// the same pattern as loadSlider()/getSlider() above. getDoubleEntry() returns std::nullopt if
    /// the text isn't a valid number, so the caller can silently keep the previous value on save.
    void loadDoubleEntry(const char* name, double value);
    std::optional<double> getDoubleEntry(const char* name);

    void initMouseButtonEvents(GladeSearchpath* gladeSearchPath);

    void showStabilizerAvMethodOptions(StrokeStabilizer::AveragingMethod method);
    void showStabilizerPreprocessorOptions(StrokeStabilizer::Preprocessor preprocessor);

private:
    Settings* settings = nullptr;
    Control* control = nullptr;
    GtkWidget* callib = nullptr;
    int dpi = 72;

#ifdef ENABLE_AUDIO
    std::vector<DeviceInfo> audioInputDevices;
    std::vector<DeviceInfo> audioOutputDevices;
    // GtkFileChooserButton is removed in GTK4 (see selectAudioFolder()); this tracks the
    // currently-selected folder in its place, since a plain GtkButton has no such state itself.
    fs::path audioFolder;
    void selectAudioFolder();
#endif

    Builder builder;
    xoj::util::GtkWindowUPtr window;

    std::unique_ptr<DeviceTestingArea> deviceTestingArea;

    LanguageConfigGui languageConfig;
    std::vector<std::unique_ptr<ButtonConfigGui>> buttonConfigs;

    LatexSettingsPanel latexPanel;
    SettingsDialogPaletteTab paletteTab;

    std::function<void()> callback;
};
