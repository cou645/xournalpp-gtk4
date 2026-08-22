#include "LatexSettingsPanel.h"

#include <algorithm>  // for max
#include <fstream>   // for ifstream, basic_istream
#include <iterator>  // for istreambuf_iterator, ope...
#include <string>    // for allocator, string
#include <variant>   // for get_if

#include <gio/gio.h>      // for GSubprocess, g_subproces...
#include <glib-object.h>  // for g_object_unref, g_object...
#include <glib.h>         // for g_error_free, GError

#include "config-features.h"  // for ENABLE_GTK_SOURCEVIEW
#ifdef ENABLE_GTK_SOURCEVIEW
#include <gtksourceview/gtksource.h>  // for gtk_source_style_scheme_...
#endif

#include "control/latex/LatexGenerator.h"    // for LatexGenerator::GenError
#include "control/settings/LatexSettings.h"  // for LatexSettings
#include "gui/Builder.h"
#include "model/Font.h"              // for XojFont
#include "util/Color.h"              // for Color
#include "util/PathUtil.h"           // for fromGFile, getTmpDir...
#include "util/PlaceholderString.h"  // for PlaceholderString
#include "util/StringUtils.h"        // for char_cast
#include "util/XojMsgBox.h"
#include "util/gtk4_helper.h"
#include "util/i18n.h"  // for FS, _F, _
#include "util/raii/CStringWrapper.h"
#include "util/raii/GObjectSPtr.h"  // for GObjectSPtr

#include "filesystem.h"  // for path, is_regular_file

class GladeSearchpath;

constexpr auto UI_FILE = "latexSettings.glade";
constexpr auto UI_PANEL_NAME = "latexSettingsPanel";

LatexSettingsPanel::LatexSettingsPanel(GladeSearchpath* gladeSearchPath):
        builder(gladeSearchPath, UI_FILE),
        panel(GTK_SCROLLED_WINDOW(builder.get(UI_PANEL_NAME))),
        cbAutoDepCheck(GTK_CHECK_BUTTON(builder.get("latexSettingsRunCheck"))),
        globalTemplateChooser(GTK_BUTTON(builder.get("latexSettingsTemplateFile"))),
        cbUseSystemFont(GTK_CHECK_BUTTON(builder.get("cbUseSystemFont"))),
        cbLatexAutocompletion(GTK_CHECK_BUTTON(builder.get("cbLatexAutocompletion"))),
        spLatexTriggerLength(GTK_SPIN_BUTTON(builder.get("spLatexTriggerLength"))),
        cbxLatexTrailingPlaceholder(GTK_COMBO_BOX_TEXT(builder.get("cbxLatexTrailingPlaceholder"))),
        cbLatexAutocompletionOnNavigation(
                GTK_CHECK_BUTTON(builder.get("cbLatexAutocompletionOnNavigation"))) {

    g_signal_connect_swapped(builder.get("latexSettingsTestBtn"), "clicked",
                             G_CALLBACK(+[](LatexSettingsPanel* self) { self->checkDeps(); }), this);
    g_signal_connect_swapped(this->globalTemplateChooser, "clicked",
                             G_CALLBACK(+[](LatexSettingsPanel* self) { self->selectGlobalTemplateFile(); }), this);
    g_signal_connect_swapped(this->cbUseSystemFont, "toggled",
                             G_CALLBACK(+[](LatexSettingsPanel* self) { self->updateWidgetSensitivity(); }), this);
    g_signal_connect_swapped(builder.get("cbUseExternalEditor"), "toggled",
                             G_CALLBACK(+[](LatexSettingsPanel* self) { self->updateWidgetSensitivity(); }), this);
    // Patch 13.19
    g_signal_connect_swapped(this->cbLatexAutocompletion, "toggled",
                             G_CALLBACK(+[](LatexSettingsPanel* self) { self->updateWidgetSensitivity(); }), this);

    // Patch 13.8: "Open dictionary" - opens LaTeX_completion.txt (creating it first if needed) with
    // the system's default application for .txt files. g_app_info_launch_default_for_uri() is used
    // rather than a platform-specific command (xdg-open, ShellExecute, ...) since it is GLib's own
    // cross-platform abstraction over exactly that, working the same way on Linux, macOS and Windows.
    g_signal_connect_swapped(
            builder.get("btnOpenLatexCompletionFile"), "clicked",
            G_CALLBACK(+[](LatexSettingsPanel* self) {
                auto completionFile = Util::getOrCreateLatexCompletionFile();
                auto uri = xoj::util::OwnedCString::assumeOwnership(
                        g_file_get_uri(Util::toGFile(completionFile).get()));
                GError* error = nullptr;
                if (!g_app_info_launch_default_for_uri(uri.get(), nullptr, &error)) {
                    std::string msg = error != nullptr ? error->message : "";
                    if (error != nullptr) {
                        g_error_free(error);
                    }
                    GtkWindow* win = GTK_WINDOW(gtk_widget_get_root(GTK_WIDGET(self->panel)));
                    XojMsgBox::showMessageToUser(win, msg, GTK_MESSAGE_ERROR);
                }
            }),
            this);

#ifdef ENABLE_GTK_SOURCEVIEW
    GtkBox* themeSelectionBox = GTK_BOX(builder.get("bxThemeSelectionContainer"));
    this->sourceViewThemeSelector = gtk_source_style_scheme_chooser_button_new();
    gtk_box_append(themeSelectionBox, sourceViewThemeSelector);

    gtk_label_set_text(GTK_LABEL(builder.get("lbSourceviewSettingsDescription")), _("LaTeX editor theme:"));

#if GTK_MAJOR_VERSION == 3
    // Widgets are visible by default in gtk4
    gtk_widget_show(sourceViewThemeSelector);
#endif
#else
    this->sourceViewThemeSelector = nullptr;

    gtk_label_set_text(GTK_LABEL(builder.get("lbSourceviewSettingsDescription")),
                       _("GtkSourceView was disabled when building Xournal++! "
                         "Some options will not be available."));
#endif
}

void LatexSettingsPanel::selectGlobalTemplateFile() {
    // GtkFileChooserButton is removed in GTK4 ("The GtkFileChooserButton widget was removed, due
    // to its shortcomings [...] You can replace it with a simple GtkButton that shows a
    // GtkFileChooserNative dialog" - GTK4 migration guide); GtkFileDialog is the current async
    // equivalent of that native dialog.
    GtkFileDialog* dialog = gtk_file_dialog_new();
    gtk_file_dialog_set_title(dialog, _("Choose a global LaTeX template file"));

    GtkFileFilter* filter = gtk_file_filter_new();
    gtk_file_filter_add_mime_type(filter, "application/x-latex");
    gtk_file_filter_add_mime_type(filter, "text/x-tex");
    xoj::util::GObjectSPtr<GListStore> filters(g_list_store_new(GTK_TYPE_FILE_FILTER), xoj::util::adopt);
    g_list_store_append(filters.get(), filter);
    g_object_unref(filter);
    gtk_file_dialog_set_filters(dialog, G_LIST_MODEL(filters.get()));

    if (fs::is_regular_file(this->globalTemplatePath)) {
        gtk_file_dialog_set_initial_file(dialog, Util::toGFile(this->globalTemplatePath).get());
    }
    GtkWindow* win = GTK_WINDOW(gtk_widget_get_root(GTK_WIDGET(this->panel)));
    gtk_file_dialog_open(
            dialog, win, nullptr,
            +[](GObject* source, GAsyncResult* result, gpointer userData) {
                auto* self = static_cast<LatexSettingsPanel*>(userData);
                GError* error = nullptr;
                if (GFile* file = gtk_file_dialog_open_finish(GTK_FILE_DIALOG(source), result, &error);
                    file != nullptr) {
                    self->globalTemplatePath = Util::fromGFile(file);
                    g_object_unref(file);
                    gtk_button_set_label(self->globalTemplateChooser,
                                         char_cast(self->globalTemplatePath.u8string()).data());
                } else if (error != nullptr) {
                    g_error_free(error);
                }
            },
            this);
    g_object_unref(dialog);
}

void LatexSettingsPanel::load(const LatexSettings& settings) {
    gtk_check_button_set_active(this->cbAutoDepCheck, settings.autoCheckDependencies);
    gtk_editable_set_text(GTK_EDITABLE(builder.get("latexDefaultEntry")), settings.defaultText.c_str());
    if (!settings.globalTemplatePath.empty()) {
        this->globalTemplatePath = settings.globalTemplatePath;
        gtk_button_set_label(this->globalTemplateChooser, char_cast(this->globalTemplatePath.u8string()).data());
    }
    gtk_editable_set_text(GTK_EDITABLE(builder.get("latexSettingsGenCmd")), settings.genCmd.c_str());


#ifdef ENABLE_GTK_SOURCEVIEW
    std::string themeId = settings.sourceViewThemeId;
    GtkSourceStyleSchemeManager* themeManager = gtk_source_style_scheme_manager_get_default();
    GtkSourceStyleScheme* theme = gtk_source_style_scheme_manager_get_scheme(themeManager, themeId.c_str());

    if (theme) {
        gtk_source_style_scheme_chooser_set_style_scheme(GTK_SOURCE_STYLE_SCHEME_CHOOSER(this->sourceViewThemeSelector),
                                                         theme);
    }
#endif

    gtk_check_button_set_active(GTK_CHECK_BUTTON(builder.get("cbShowLineNumbers")), settings.sourceViewShowLineNumbers);
    gtk_check_button_set_active(GTK_CHECK_BUTTON(builder.get("cbAutoIndent")), settings.sourceViewAutoIndent);
    gtk_check_button_set_active(GTK_CHECK_BUTTON(builder.get("cbSyntaxHighlight")), settings.sourceViewSyntaxHighlight);

    // Editor font
    std::string editorFontDescription{settings.editorFont.asString()};
    gtk_font_chooser_set_font(GTK_FONT_CHOOSER(builder.get("selBtnEditorFont")), editorFontDescription.c_str());

    // Should we use the custom editor font?
    gtk_check_button_set_active(this->cbUseSystemFont, !settings.useCustomEditorFont);

    // Editor word wrap.
    gtk_check_button_set_active(GTK_CHECK_BUTTON(builder.get("cbWordWrap")), settings.editorWordWrap);

    // External editor
    gtk_check_button_set_active(GTK_CHECK_BUTTON(builder.get("cbUseExternalEditor")), settings.useExternalEditor);
    gtk_check_button_set_active(GTK_CHECK_BUTTON(builder.get("cbExternalEditorAutoConfirm")),
                                settings.externalEditorAutoConfirm);
    gtk_editable_set_text(GTK_EDITABLE(builder.get("latexExternalEditorCmd")), settings.externalEditorCmd.c_str());
    gtk_editable_set_text(GTK_EDITABLE(builder.get("latexTemporaryFileExt")), settings.temporaryFileExt.c_str());

    // Patch 13.8
    gtk_check_button_set_active(this->cbLatexAutocompletion, settings.autocompletionEnabled);

    // Patch 13.17
    gtk_spin_button_set_value(this->spLatexTriggerLength, settings.autocompletionTriggerLength);
    gtk_combo_box_set_active(GTK_COMBO_BOX(this->cbxLatexTrailingPlaceholder),
                             settings.autocompletionTrailingPlaceholder);

    // Patch 13.18
    gtk_check_button_set_active(this->cbLatexAutocompletionOnNavigation, settings.autocompletionOnNavigation);

    this->updateWidgetSensitivity();
}

void LatexSettingsPanel::save(LatexSettings& settings) {
    settings.autoCheckDependencies = gtk_check_button_get_active(this->cbAutoDepCheck);
    settings.defaultText = gtk_editable_get_text(GTK_EDITABLE(builder.get("latexDefaultEntry")));
    settings.globalTemplatePath = this->globalTemplatePath;
    settings.genCmd = gtk_editable_get_text(GTK_EDITABLE(builder.get("latexSettingsGenCmd")));

#ifdef ENABLE_GTK_SOURCEVIEW
    GtkSourceStyleScheme* theme = gtk_source_style_scheme_chooser_get_style_scheme(
            GTK_SOURCE_STYLE_SCHEME_CHOOSER(this->sourceViewThemeSelector));
    settings.sourceViewThemeId = gtk_source_style_scheme_get_id(theme);
#endif

    settings.sourceViewShowLineNumbers =
            gtk_check_button_get_active(GTK_CHECK_BUTTON(builder.get("cbShowLineNumbers")));
    settings.sourceViewAutoIndent = gtk_check_button_get_active(GTK_CHECK_BUTTON(builder.get("cbAutoIndent")));
    settings.sourceViewSyntaxHighlight =
            gtk_check_button_get_active(GTK_CHECK_BUTTON(builder.get("cbSyntaxHighlight")));

    GtkFontChooser* fontSelector = GTK_FONT_CHOOSER(builder.get("selBtnEditorFont"));
    settings.editorFont = xoj::util::OwnedCString::assumeOwnership(gtk_font_chooser_get_font(fontSelector)).get();
    settings.useCustomEditorFont = !gtk_check_button_get_active(this->cbUseSystemFont);
    settings.editorWordWrap = gtk_check_button_get_active(GTK_CHECK_BUTTON(builder.get("cbWordWrap")));

    settings.useExternalEditor = gtk_check_button_get_active(GTK_CHECK_BUTTON(builder.get("cbUseExternalEditor")));
    settings.externalEditorAutoConfirm =
            gtk_check_button_get_active(GTK_CHECK_BUTTON(builder.get("cbExternalEditorAutoConfirm")));
    settings.externalEditorCmd = gtk_editable_get_text(GTK_EDITABLE(builder.get("latexExternalEditorCmd")));
    settings.temporaryFileExt = gtk_editable_get_text(GTK_EDITABLE(builder.get("latexTemporaryFileExt")));

    // Patch 13.8
    settings.autocompletionEnabled = gtk_check_button_get_active(this->cbLatexAutocompletion);

    // Patch 13.17: explicitly clamped to a minimum of 1 here (in addition to the spin button's own
    // lower bound in the .glade adjustment) - a value below 1 wouldn't correspond to anything typable
    // right after a lone backslash.
    settings.autocompletionTriggerLength =
            std::max(1, static_cast<int>(gtk_spin_button_get_value_as_int(this->spLatexTriggerLength)));
    settings.autocompletionTrailingPlaceholder =
            gtk_combo_box_get_active(GTK_COMBO_BOX(this->cbxLatexTrailingPlaceholder));

    // Patch 13.18
    settings.autocompletionOnNavigation = gtk_check_button_get_active(this->cbLatexAutocompletionOnNavigation);
}

void LatexSettingsPanel::checkDeps() {
    LatexSettings settings;
    this->save(settings);
    std::string msg;
    bool fail = false;

    if (fs::is_regular_file(settings.globalTemplatePath)) {
        // Assume the file is encoded as UTF-8 (open in binary mode to avoid surprises)
        std::ifstream is(settings.globalTemplatePath, std::ios_base::binary);
        if (!is.is_open()) {
            msg = FS(_F("Unable to open global template file at {1}. Does it exist?") %
                     settings.globalTemplatePath.u8string());
            fail = true;
        } else {
            std::string templ(std::istreambuf_iterator<char>(is), {});
            std::string sample = LatexGenerator::templateSub(settings.defaultText, templ, Colors::black);
            auto const& tmpDir = Util::getTmpDirSubfolder("tex");
            auto result = LatexGenerator(settings).asyncRun(tmpDir, sample);
            if (auto* proc = std::get_if<GSubprocess*>(&result)) {
                GError* err = nullptr;
                if (g_subprocess_wait_check(*proc, nullptr, &err)) {
                    msg = _("Sample LaTeX file generated successfully.");
                } else {
                    msg = FS(_F("Error: {1}. Please check the contents of {2}") % err->message % tmpDir.u8string());
                    g_error_free(err);
                    fail = true;
                }
                g_object_unref(*proc);
            } else if (auto* err = std::get_if<LatexGenerator::GenError>(&result)) {
                msg = err->message;
                fail = true;
            }
        }
    } else {
        msg = FS(_F("Error: {1} is not a regular file. Please check your LaTeX template file settings. ") %
                 settings.globalTemplatePath.u8string());
        fail = true;
    }

    GtkWindow* win = GTK_WINDOW(gtk_widget_get_root(GTK_WIDGET(panel)));
    XojMsgBox::showMessageToUser(win, msg, fail ? GTK_MESSAGE_ERROR : GTK_MESSAGE_INFO);
}

void LatexSettingsPanel::updateWidgetSensitivity() {
    bool useSystemFont = gtk_check_button_get_active(this->cbUseSystemFont);

    // Only select a custom font if we're not using the system's.
    gtk_widget_set_sensitive(builder.get("boxCustomFontOptions"), !useSystemFont);

#ifndef ENABLE_GTK_SOURCEVIEW
    gtk_widget_set_sensitive(builder.get("bxGtkSourceviewSettings"), false);
#endif

    auto useExternalEditor = gtk_check_button_get_active(GTK_CHECK_BUTTON(builder.get("cbUseExternalEditor")));
    gtk_widget_set_sensitive(builder.get("cbExternalEditorAutoConfirm"), useExternalEditor);
    gtk_widget_set_sensitive(builder.get("latexExternalEditorCmd"), useExternalEditor);
    gtk_widget_set_sensitive(builder.get("latexTemporaryFileExt"), useExternalEditor);

    // Patch 13.19: every other widget in the "Autocompletion" frame is greyed out while the feature
    // itself is disabled - only the checkbox and its own label stay active, so it can be turned back
    // on.
    bool autocompletionEnabled = gtk_check_button_get_active(this->cbLatexAutocompletion);
    gtk_widget_set_sensitive(builder.get("boxLatexTriggerLength"), autocompletionEnabled);
    gtk_widget_set_sensitive(builder.get("boxLatexTrailingPlaceholder"), autocompletionEnabled);
    gtk_widget_set_sensitive(GTK_WIDGET(this->cbLatexAutocompletionOnNavigation), autocompletionEnabled);
    gtk_widget_set_sensitive(builder.get("lbLatexCompletionDescription"), autocompletionEnabled);
    gtk_widget_set_sensitive(builder.get("btnOpenLatexCompletionFile"), autocompletionEnabled);
}
