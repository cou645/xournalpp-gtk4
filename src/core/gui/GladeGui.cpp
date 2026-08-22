#include "GladeGui.h"

#include <cstdlib>  // for exit

#include <glib-object.h>  // for g_object_unref
#include <glib.h>         // for g_error_free, GError, g_warning

#include "util/PlaceholderString.h"  // for PlaceholderString
#include "util/StringUtils.h"        // for char_cast
#include "util/XojMsgBox.h"          // for XojMsgBox
#include "util/i18n.h"               // for FS, _F
#include "util/raii/CStringWrapper.h"  // for OwnedCString

#include "GladeSearchpath.h"  // for GladeSearchpath
#include "filesystem.h"       // for path

GladeGui::GladeGui(GladeSearchpath* gladeSearchPath, const std::string& glade, const std::string& mainWnd) {
    this->gladeSearchPath = gladeSearchPath;

    auto filepath = this->gladeSearchPath->findFile("", glade);

    GError* error = nullptr;
    builder.reset(gtk_builder_new(), xoj::util::adopt);

    if (!gtk_builder_add_from_file(builder.get(), char_cast(filepath.u8string().c_str()), &error)) {
        // showErrorAndQuit() renders this string as Pango markup, so any untrusted/arbitrary text
        // (the GError's own message can contain raw '<'/'>' - e.g. GTK4 quoting an unhandled XML
        // tag like "<packing>") must be escaped first, or GtkLabel fails to parse it as markup.
        auto escapedGlade = xoj::util::OwnedCString::assumeOwnership(g_markup_escape_text(glade.c_str(), -1));
        auto pathU8 = filepath.u8string();
        auto pathSv = char_cast(pathU8);
        auto escapedPath = xoj::util::OwnedCString::assumeOwnership(
                g_markup_escape_text(pathSv.data(), static_cast<gssize>(pathSv.size())));
        std::string msg =
                FS(_F("Error loading glade file \"{1}\" (try to load \"{2}\")") % escapedGlade.get() % escapedPath.get());

        if (error != nullptr) {
            auto escapedError = xoj::util::OwnedCString::assumeOwnership(g_markup_escape_text(error->message, -1));
            msg += "\n";
            msg += escapedError.get();
            g_error_free(error);
        }
        XojMsgBox::showErrorAndQuit(msg, -1);
    }

    this->window = get(mainWnd);
}

GladeGui::~GladeGui() {
    if (!gtk_widget_get_parent(window)) {
        // GladeGui only ever wraps MainWindow's top-level "mainWindow", so `window` is always a GtkWindow here.
#if GTK_MAJOR_VERSION == 3
        gtk_widget_destroy(window);
#else
        gtk_window_destroy(GTK_WINDOW(window));
#endif
    }
}

auto GladeGui::get(const std::string& name) -> GtkWidget* {
    GtkWidget* w = GTK_WIDGET(gtk_builder_get_object(builder.get(), name.c_str()));
    if (w == nullptr) {
        g_warning("GladeGui::get: Could not find glade Widget: \"%s\"", name.c_str());
    }
    return w;
}

auto GladeGui::getWindow() const -> GtkWidget* { return this->window; }

auto GladeGui::getGladeSearchPath() const -> GladeSearchpath* { return this->gladeSearchPath; }

auto GladeGui::getBuilder() const -> GtkBuilder* { return this->builder.get(); }
