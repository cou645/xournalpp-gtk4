/*
 * Xournal++
 *
 * Latex settings panel
 *
 * @author Xournal++ Team
 * https://github.com/xournalpp/xournalpp
 *
 * @license GNU GPLv2 or later
 */

#pragma once

#include <gtk/gtk.h>  // for GtkToggleButton, GtkFileChooser, GtkWidget

#include "gui/Builder.h"
#include "filesystem.h"  // for path

class GladeSearchpath;
class LatexSettings;

class LatexSettingsPanel {
public:
    explicit LatexSettingsPanel(GladeSearchpath*);
    LatexSettingsPanel(const LatexSettingsPanel&) = delete;
    LatexSettingsPanel& operator=(const LatexSettingsPanel&) = delete;
    LatexSettingsPanel(const LatexSettingsPanel&&) = delete;
    LatexSettingsPanel& operator=(const LatexSettingsPanel&&) = delete;

    void load(const LatexSettings& settings);
    void save(LatexSettings& settings);

    inline GtkWidget* getPanel() const { return GTK_WIDGET(panel); }

private:
    void checkDeps();
    // GtkFileChooserButton is removed in GTK4 (see selectGlobalTemplateFile()).
    void selectGlobalTemplateFile();

    /**
     * @brief Update whether options accept input ("grayed-out" or not)
     *    based on the current panel state.
     */
    void updateWidgetSensitivity();

    Builder builder;
    GtkScrolledWindow* panel;

    GtkCheckButton* cbAutoDepCheck;
    GtkButton* globalTemplateChooser;
    // Tracks the selected file in place of GtkFileChooserButton's own state (removed in GTK4;
    // see selectGlobalTemplateFile()).
    fs::path globalTemplatePath;
    GtkWidget* sourceViewThemeSelector;
    GtkCheckButton* cbUseSystemFont;
    /// Patch 13.8: "Enable autocompletion" checkbox in the new "Autocompletion" frame.
    GtkCheckButton* cbLatexAutocompletion;
    /// Patch 13.17: minimum letters typed after the backslash before the popup can open.
    GtkSpinButton* spLatexTriggerLength;
    /// Patch 13.17: which character (if any) is appended after a term with a placeholder of its own.
    GtkComboBoxText* cbxLatexTrailingPlaceholder;
    /// Patch 13.18: "Allow cursor navigation alone to trigger the popup" checkbox.
    GtkCheckButton* cbLatexAutocompletionOnNavigation;
};
