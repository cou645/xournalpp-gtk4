#include "MainWindow.h"

#include <regex>

#include <gdk-pixbuf/gdk-pixbuf.h>  // for gdk_pixbuf_new_fr...
#include <gdk/gdk.h>                // for gdk_screen_get_de...
#include <gio/gio.h>                // for g_cancellable_is_...
#include <gtk/gtkcssprovider.h>     // for gtk_css_provider_...

#include "control/AudioController.h"                    // for AudioController
#include "control/DocumentTabs.h"
#include "control/Control.h"                            // for Control
#include "control/DeviceListHelper.h"                   // for getSourceMapping
#include "control/ScrollHandler.h"                      // for ScrollHandler
#include "control/actions/ActionDatabase.h"             // for ActionDatabase
#include "control/jobs/XournalScheduler.h"              // for XournalScheduler
#include "control/layer/LayerController.h"              // for LayerController
#include "control/settings/Settings.h"                  // for Settings
#include "control/settings/SettingsEnums.h"             // for SCROLLBAR_HIDE_HO...
#include "control/zoom/ZoomControl.h"                   // for ZoomControl
#include "gui/FloatingToolbox.h"                        // for FloatingToolbox
#include "gui/GladeGui.h"                               // for GladeGui
#include "gui/PdfFloatingToolbox.h"                     // for PdfFloatingToolbox
#include "gui/SearchBar.h"                              // for SearchBar
#include "gui/inputdevices/InputEvents.h"               // for INPUT_DEVICE_TOUC...
#include "gui/menus/menubar/Menubar.h"                  // for Menubar
#include "gui/menus/menubar/ToolbarSelectionSubmenu.h"  // for ToolbarSelectionSubmenu
#include "gui/scroll/ScrollHandling.h"                  // for ScrollHandling
#include "gui/sidebar/Sidebar.h"                        // for Sidebar
#include "gui/toolbarMenubar/ToolMenuHandler.h"         // for ToolMenuHandler
#include "gui/toolbarMenubar/model/ToolbarData.h"       // for ToolbarData
#include "gui/toolbarMenubar/model/ToolbarModel.h"      // for ToolbarModel
#include "gui/widgets/SpinPageAdapter.h"                // for SpinPageAdapter
#include "gui/widgets/XournalWidget.h"                  // for gtk_xournal_get_l...
#include "util/GListView.h"                             // for GListView, GListV...
#include "util/GtkUtil.h"                               // for getWidgetDPI
#include "util/PathUtil.h"                              // for getConfigFile
#include "util/StringUtils.h"                           // for char_cast
#include "util/Util.h"                                  // for execInUiThread, npos
#include "util/XojMsgBox.h"                             // for XojMsgBox
#include "util/glib_casts.h"                            // for wrap_for_once_v
#include "util/gtk4_helper.h"                           // for gtk_widget_get_width
#include "util/i18n.h"                                  // for FS, _F
#include "util/raii/CStringWrapper.h"                   // for OwnedCString

#include "GladeSearchpath.h"     // for GladeSearchpath
#include "ToolbarDefinitions.h"  // for TOOLBAR_DEFINITIO...
#include "Mirrors.h"             // for Mirrors
#include "PageView.h"            // for XojPageView
#include "XournalView.h"         // for XournalView
#include "config-dev.h"          // for TOOLBAR_CONFIG
#include "filesystem.h"          // for path, exists

#ifdef __APPLE__
// the following header file contains a definition of struct Point that conflicts with model/Point.h
#define Point Point_CF
#include <CoreFoundation/CoreFoundation.h>
#undef Point
#endif

using std::string;


static void themeCallback(GObject*, GParamSpec*, gpointer data) { static_cast<MainWindow*>(data)->updateColorscheme(); }

MainWindow::MainWindow(GladeSearchpath* gladeSearchPath, Control* control, GtkApplication* parent):
        GladeGui(gladeSearchPath, "main.glade", "mainWindow"),
        control(control),
        toolbar(std::make_unique<ToolMenuHandler>(control, this)),
        menubar(std::make_unique<Menubar>()) {
    gtk_window_set_application(GTK_WINDOW(getWindow()), parent);

    panedContainerWidget.reset(get("panelMainContents"), xoj::util::ref);
    boxContainerWidget.reset(get("mainContentContainer"), xoj::util::ref);
    mainContentWidget.reset(get("boxContents"), xoj::util::ref);
    sidebarWidget.reset(get("sidebar"), xoj::util::ref);

    loadMainCSS(gladeSearchPath, "xournalpp.css");

    GtkOverlay* overlay = GTK_OVERLAY(get("mainOverlay"));
    this->pdfFloatingToolBox = std::make_unique<PdfFloatingToolbox>(this, overlay);
    this->floatingToolbox = std::make_unique<FloatingToolbox>(this, overlay);

    for (size_t i = 0; i < TOOLBAR_DEFINITIONS_LEN; i++) {
        this->toolbarWidgets[i].reset(get(TOOLBAR_DEFINITIONS[i].guiName), xoj::util::ref);
    }

    initXournalWidget();

    setSidebarVisible(control->getSettings()->isSidebarVisible());

    // Window handler
#if GTK_MAJOR_VERSION == 3
    g_signal_connect(this->window, "delete-event", xoj::util::wrap_for_g_callback_v<deleteEventCallback>,
                     this->control);
#else
    // GTK4 replaces GtkWidget's "delete-event" with GtkWindow's "close-request".
    g_signal_connect(this->window, "close-request", xoj::util::wrap_for_g_callback_v<closeRequestCallback>,
                     this->control);
#endif
#if GTK_MAJOR_VERSION == 3
    g_signal_connect(this->window, "notify::is-maximized", xoj::util::wrap_for_g_callback_v<windowMaximizedCallback>,
                     this);
#else
    g_signal_connect(this->window, "notify::maximized", xoj::util::wrap_for_g_callback_v<windowMaximizedCallback>,
                     this);
#endif

#if GTK_MAJOR_VERSION == 3
    g_signal_connect(
            this->window, "configure-event", G_CALLBACK(+[](GtkWidget* widget, GdkEvent*, gpointer self) -> gboolean {
                auto win = static_cast<MainWindow*>(self);
                GdkWindow* gdkWindow = gtk_widget_get_window(widget);
                GdkDisplay* display = gdkWindow ? gdk_window_get_display(gdkWindow) : nullptr;
                GdkMonitor* monitor = display ? gdk_display_get_monitor_at_window(display, gdkWindow) : nullptr;
                if (monitor && monitor != win->lastMonitor) {
                    win->lastMonitor = monitor;
                    const char* monitorName = gdk_monitor_get_model(monitor);
                    g_debug("Window moved to monitor \"%s\"", monitorName);
                    win->setDPI();
                }
                return false;
            }),
            this);

    // "watch over" all key events
    auto keyPropagate = +[](GtkWidget* w, GdkEvent* e, gpointer) {
        return gtk_window_propagate_key_event(GTK_WINDOW(w), (GdkEventKey*)(e));
    };
    g_signal_connect(this->window, "key-press-event", G_CALLBACK(keyPropagate), nullptr);
    g_signal_connect(this->window, "key-release-event", G_CALLBACK(keyPropagate), nullptr);
#else
    // GTK4 replaces "configure-event"-based DIY monitor-change detection with a direct signal on
    // the window's GdkSurface - only available once realized, so connect there.
    g_signal_connect(this->window, "realize", G_CALLBACK(+[](GtkWidget* widget, gpointer self) {
                         GdkSurface* surface = gtk_native_get_surface(GTK_NATIVE(widget));
                         g_signal_connect(surface, "enter-monitor",
                                         G_CALLBACK(+[](GdkSurface*, GdkMonitor* monitor, gpointer self) {
                                             auto win = static_cast<MainWindow*>(self);
                                             if (monitor != win->lastMonitor) {
                                                 win->lastMonitor = monitor;
                                                 const char* monitorName = gdk_monitor_get_model(monitor);
                                                 g_debug("Window moved to monitor \"%s\"", monitorName);
                                                 win->setDPI();
                                             }
                                         }),
                                         self);
                     }),
                     this);

    // Todo(gtk4): the GTK3 code above force-propagated every key event to the window's
    // accelerators even when a child widget had focus. Needs verification once the app can
    // actually run under GTK4 whether this is still necessary (GTK4 shortcut/action-based
    // activation may already cover it) and, if so, the GtkEventControllerKey-based replacement.
#endif

    updateScrollbarSidebarPosition();

    gtk_window_set_default_size(GTK_WINDOW(this->window), control->getSettings()->getMainWndWidth(),
                                control->getSettings()->getMainWndHeight());

    if (control->getSettings()->isMainWndMaximized()) {
        gtk_window_maximize(GTK_WINDOW(this->window));
    } else {
        gtk_window_unmaximize(GTK_WINDOW(this->window));
    }

    Util::execInUiThread([=]() {
        // Execute after the window is visible, else the check won't work
        control->setShowMenubar(control->getSettings()->isMenubarVisible());
    });

    // Drag and Drop
#if GTK_MAJOR_VERSION == 3
    g_signal_connect(this->window, "drag-data-received", G_CALLBACK(dragDataRecived), this);

    gtk_drag_dest_set(this->window, GTK_DEST_DEFAULT_ALL, nullptr, 0, GDK_ACTION_COPY);
    gtk_drag_dest_add_uri_targets(this->window);
    gtk_drag_dest_add_image_targets(this->window);
    gtk_drag_dest_add_text_targets(this->window);
#else
    GType acceptedTypes[] = {GDK_TYPE_FILE_LIST, GDK_TYPE_TEXTURE, G_TYPE_STRING};
    GtkDropTarget* dropTarget = gtk_drop_target_new(G_TYPE_INVALID, GDK_ACTION_COPY);
    gtk_drop_target_set_gtypes(dropTarget, acceptedTypes, G_N_ELEMENTS(acceptedTypes));
    g_signal_connect(dropTarget, "drop", G_CALLBACK(dragDataRecived), this);
    gtk_widget_add_controller(this->window, GTK_EVENT_CONTROLLER(dropTarget));
#endif

    g_signal_connect(gtk_widget_get_settings(this->window), "notify::gtk-theme-name", G_CALLBACK(themeCallback), this);
    g_signal_connect(gtk_widget_get_settings(this->window), "notify::gtk-application-prefer-dark-theme",
                     G_CALLBACK(themeCallback), this);

    updateColorscheme();
}

void MainWindow::populate(GladeSearchpath* gladeSearchPath) {

    toolbar->populate(gladeSearchPath);
    menubar->populate(gladeSearchPath, this);
#if GTK_MAJOR_VERSION == 4
    menubar->addShortcutsTo(this->window);
    for (auto& tab: this->tabViews) {
        // Before the shortcuts of the scrolled window itself
        menubar->addShortcutsTo(tab.window);
    }
#endif

    // need to create tool buttons registered in plugins, so they can be added to toolbars
    control->registerPluginToolButtons(this->toolbar.get());

    createToolbar();

    setToolbarVisible(control->getSettings()->isToolbarVisible());
}

GMenuModel* MainWindow::getMenuModel() const { return menubar->getModel(); }

MainWindow::~MainWindow() {
    // GTK switches between the tabs while it destroys them
    g_signal_handlers_disconnect_by_data(this->notebook, this);
    g_signal_handlers_disconnect_by_data(this->window, this);
}

struct ThemeProperties {
    bool dark;
    bool darkSuffix;
    std::string rootname;  ///< Name without any putative -dark suffix
};
static ThemeProperties getThemeProperties(GtkWidget* w) {
    xoj::util::OwnedCString name;
    [[maybe_unused]] bool useEnv = false;
    // Gtk prioritizes GTK_THEME over GtkSettings content
    // cf https://gitlab.gnome.org/GNOME/gtk/blob/90d84a2af8b367bd5a5312b3fa3b67563462c0ef/gtk/gtksettings.c#L1567-L1622
    if (auto* p = g_getenv("GTK_THEME")) {
        *(name.contentReplacer()) = g_strdup(p);
        useEnv = true;
    } else {
        g_object_get(gtk_widget_get_settings(w), "gtk-theme-name", name.contentReplacer(), nullptr);
    }

    // Try to figure out if the theme is dark or light
    // Some themes handle their dark variant via "gtk-application-prefer-dark-theme" while other just append "-dark"
    const std::regex nameparser("([a-zA-Z0-9_\\.-]+?)([:-][dD]ark)?");
    std::cmatch sm;
    std::regex_match(name.get(), sm, nameparser);

    ThemeProperties props;
    if (sm.size() < 3) {
        g_warning("Fails to extract theme root name from: \"%s\"", name.get());
        props.rootname = name.get();
        props.darkSuffix = false;
    } else {
        props.rootname = sm[1];
        props.darkSuffix = sm[2].length() > 0;
    }
    gboolean dark = false;

#ifdef __APPLE__
    if (!useEnv) {
        CFStringRef interfaceStyle =
                (CFStringRef)CFPreferencesCopyAppValue(CFSTR("AppleInterfaceStyle"), kCFPreferencesCurrentApplication);
        if (interfaceStyle) {
            char buffer[128];
            if (CFStringGetCString(interfaceStyle, buffer, sizeof(buffer), kCFStringEncodingUTF8)) {
                std::string style = buffer;
                if (auto pos = style.find("Dark"); pos != std::string::npos) {
                    dark = true;
                }
            }
        }
    }
#else
    g_object_get(gtk_widget_get_settings(w), "gtk-application-prefer-dark-theme", &dark, nullptr);
#endif

    g_debug("Extracted theme info: Name = %s, rootname = %s, dark = %s", name.get(), props.rootname.c_str(),
            dark ? "true" : "false");

    props.dark = props.darkSuffix || dark;  // Some themes handle their dark variant via this setting

    return props;
}

void MainWindow::updateColorscheme() {
    g_signal_handlers_block_by_func(gtk_widget_get_settings(this->window),
                                    reinterpret_cast<gpointer>(G_CALLBACK(themeCallback)), this);
    auto variant = control->getSettings()->getThemeVariant();
    if (variant == THEME_VARIANT_USE_SYSTEM) {
        gtk_settings_reset_property(gtk_widget_get_settings(this->window), "gtk-application-prefer-dark-theme");
        if (modifiedGtkSettingsTheme) {
            // Some bug in Gtk makes an infinite loop despite us blocking the signals
            gtk_settings_reset_property(gtk_widget_get_settings(this->window), "gtk-theme-name");
            modifiedGtkSettingsTheme = false;
        }
    }
    auto props = getThemeProperties(this->window);

    this->darkMode = (props.dark && variant != THEME_VARIANT_FORCE_LIGHT) || variant == THEME_VARIANT_FORCE_DARK;

    // Set up icons
    {
        const auto uiPath = this->getGladeSearchPath()->getFirstSearchPath();
        const auto lightColorIcons = (uiPath / "iconsColor-light");
        const auto darkColorIcons = (uiPath / "iconsColor-dark");
        const auto lightLucideIcons = (uiPath / "iconsLucide-light");
        const auto darkLucideIcons = (uiPath / "iconsLucide-dark");

        // icon load order from lowest priority to highest priority
        std::vector<fs::path> iconLoadOrder = {};
        const auto chosenTheme = control->getSettings()->getIconTheme();
        switch (chosenTheme) {
            case ICON_THEME_COLOR:
                iconLoadOrder = {darkLucideIcons, lightLucideIcons, darkColorIcons, lightColorIcons};
                break;
            case ICON_THEME_LUCIDE:
                iconLoadOrder = {darkColorIcons, lightColorIcons, darkLucideIcons, lightLucideIcons};
                break;
            default:
                g_message("Unknown icon theme!");
        }

        if (this->darkMode) {
            for (size_t i = 0; 2 * i + 1 < iconLoadOrder.size(); ++i) {
                std::swap(iconLoadOrder[2 * i], iconLoadOrder[2 * i + 1]);
            }
        }

#if GTK_MAJOR_VERSION == 3
        for (auto& p: iconLoadOrder) {
            gtk_icon_theme_prepend_search_path(gtk_icon_theme_get_default(), char_cast(p.u8string().c_str()));
        }
#else
        // GTK4 dropped prepend_search_path (only an appending add_search_path remains); iterating
        // in reverse and appending reproduces the same final priority order forward-iterated
        // prepending gave under GTK3.
        GtkIconTheme* iconTheme = gtk_icon_theme_get_for_display(gtk_widget_get_display(GTK_WIDGET(this->window)));
        for (auto it = iconLoadOrder.rbegin(); it != iconLoadOrder.rend(); ++it) {
            gtk_icon_theme_add_search_path(iconTheme, char_cast(it->u8string().c_str()));
        }
#endif
    }

    if (this->darkMode) {
        gtk_widget_add_css_class(GTK_WIDGET(this->window), "darkMode");
        g_object_set(gtk_widget_get_settings(this->window), "gtk-application-prefer-dark-theme", true, nullptr);
    } else {
        gtk_widget_remove_css_class(GTK_WIDGET(this->window), "darkMode");
        g_object_set(gtk_widget_get_settings(this->window), "gtk-application-prefer-dark-theme", false, nullptr);
        if (props.darkSuffix) {  // The active theme is all dark. Remove the trailing "-dark"
            g_object_set(gtk_widget_get_settings(this->window), "gtk-theme-name", props.rootname.c_str(), nullptr);
            modifiedGtkSettingsTheme = true;
        }
    }

    {
        gchar* name = nullptr;
        g_object_get(gtk_widget_get_settings(this->window), "gtk-theme-name", &name, nullptr);
        g_debug("Theme name: %s", name);
        g_debug("Modified in GtkSettings: %s", modifiedGtkSettingsTheme ? "true" : "false");
        g_free(name);
        gboolean gtkdark = true;
        g_object_get(gtk_widget_get_settings(this->window), "gtk-application-prefer-dark-theme", &gtkdark, nullptr);
        g_debug("Theme variant: %s", gtkdark ? "dark" : "light");
        g_debug("Icon theme: %s", iconThemeToString(control->getSettings()->getIconTheme()));
    }
    g_signal_handlers_unblock_by_func(gtk_widget_get_settings(this->window), reinterpret_cast<gpointer>(themeCallback),
                                      this);
}

void MainWindow::initXournalWidget() {
    this->mirrors = std::make_unique<Mirrors>();

    this->notebook = gtk_notebook_new();
    gtk_widget_set_name(this->notebook, "documentTabs");
    gtk_notebook_set_scrollable(GTK_NOTEBOOK(this->notebook), true);
    gtk_notebook_set_show_border(GTK_NOTEBOOK(this->notebook), false);
    gtk_widget_set_vexpand(this->notebook, true);
#if GTK_MAJOR_VERSION == 4
    gtk_widget_set_focusable(this->notebook, false);  // The keyboard belongs to the document
#endif
    GtkWidget* newTab = gtk_button_new_from_icon_name("list-add-symbolic");
    gtk_widget_set_tooltip_text(newTab, _("New tab"));
    gtk_widget_set_focus_on_click(newTab, false);
    gtk_widget_add_css_class(newTab, "flat");
    gtk_actionable_set_action_name(GTK_ACTIONABLE(newTab), "win.new-file");
    gtk_notebook_set_action_widget(GTK_NOTEBOOK(this->notebook), newTab, GTK_PACK_END);
    gtk_box_append(GTK_BOX(get("boxContents")), this->notebook);

    addView(0);

    g_signal_connect(this->notebook, "switch-page", G_CALLBACK(tabClicked), this);
    // Ctrl+Page Up/Down change the page of the document, not the tab
    g_signal_connect(this->notebook, "change-current-page", G_CALLBACK(+[](GtkNotebook* nb, gint, gpointer) -> gboolean {
                         g_signal_stop_emission_by_name(nb, "change-current-page");
                         return true;
                     }),
                     this);
#if GTK_MAJOR_VERSION == 4
    g_signal_connect_swapped(this->window, "notify::fullscreened", G_CALLBACK(+[](MainWindow* self) {
                                 self->updateTabTitles();
                             }),
                             this);
#endif
}

void MainWindow::tabClicked(GtkNotebook* notebook, GtkWidget*, guint index, MainWindow* win) {
    if (!win->changingTabs) {
        // DocumentTabs exchanges the document first, and may have to wait for a job
        g_signal_stop_emission_by_name(notebook, "switch-page");
        win->control->getTabs()->show(index);
    }
}

void MainWindow::addView(size_t index) {
    TabView tab{};
    tab.window = gtk_scrolled_window_new();
    gtk_widget_set_vexpand(tab.window, true);
    tab.scrollHandling = std::make_unique<ScrollHandling>(GTK_SCROLLED_WINDOW(tab.window));
    tab.xournal =
            std::make_unique<XournalView>(tab.window, control, tab.scrollHandling.get(), this->mirrors.get());

    GtkWidget* box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    tab.label = gtk_label_new(nullptr);
    gtk_label_set_ellipsize(GTK_LABEL(tab.label), PANGO_ELLIPSIZE_MIDDLE);
    gtk_label_set_max_width_chars(GTK_LABEL(tab.label), 24);
    gtk_box_append(GTK_BOX(box), tab.label);
    GtkWidget* close = gtk_button_new_from_icon_name("window-close-symbolic");
    gtk_widget_set_tooltip_text(close, _("Close tab"));
    gtk_widget_set_focus_on_click(close, false);
    gtk_widget_add_css_class(close, "flat");
    g_object_set_data(G_OBJECT(close), "view", tab.window);
    g_signal_connect(close, "clicked", G_CALLBACK(+[](GtkButton* button, gpointer d) {
                         auto* self = static_cast<MainWindow*>(d);
                         auto* view = GTK_WIDGET(g_object_get_data(G_OBJECT(button), "view"));
                         const int n = gtk_notebook_page_num(GTK_NOTEBOOK(self->notebook), view);
                         if (n >= 0) {
                             self->control->getTabs()->close(static_cast<size_t>(n));
                         }
                     }),
                     this);
    gtk_box_append(GTK_BOX(box), close);

    auto* view = tab.xournal.get();
    auto* window = tab.window;
    this->tabViews.insert(this->tabViews.begin() + static_cast<std::ptrdiff_t>(index), std::move(tab));

    setGtkTouchscreenScrollingForDeviceMapping();
    updateScrollbarPosition();

#if GTK_MAJOR_VERSION == 4
    menubar->addShortcutsTo(window);  // Does nothing for the first tab, see populate()
#endif

    this->changingTabs = true;
    gtk_notebook_insert_page(GTK_NOTEBOOK(this->notebook), window, box, static_cast<int>(index));
#if GTK_MAJOR_VERSION == 3
    gtk_widget_show_all(this->notebook);
#endif
    auto* zoom = control->getZoomControl();
    if (this->xournal) {
        zoom->connectView(window, view);
        switchView(view, zoom->getZoom(), zoom->isZoomFitMode());
    } else {
        this->xournal = view;
        zoom->initZoomHandler(this->window, window, view, control);
        this->mirrors->setView(view);
    }
    gtk_notebook_set_current_page(GTK_NOTEBOOK(this->notebook), static_cast<int>(index));
    this->changingTabs = false;
    view->requestFocus();
}

void MainWindow::showView(size_t index) {
    auto* view = this->tabViews[index].xournal.get();
    const auto position = view->getParked();
    switchView(view, position.zoom, position.zoomFit);

    this->changingTabs = true;
    gtk_notebook_set_current_page(GTK_NOTEBOOK(this->notebook), static_cast<int>(index));
    this->changingTabs = false;
    view->requestFocus();
}

void MainWindow::switchView(XournalView* view, double newZoom, bool zoomFit) {
    auto* zoom = control->getZoomControl();
    auto* scheduler = control->getScheduler();
    // Pages which are being rendered use the zoom
    scheduler->lock();
    this->xournal->park(zoom->getZoom(), zoom->isZoomFitMode());
    this->xournal = view;
    zoom->showView(view, newZoom, zoomFit);
    scheduler->unlock();

    this->mirrors->setView(view);
    this->pdfFloatingToolBox->userCancelSelection();
    this->floatingToolbox->hide();
}

void MainWindow::removeView(size_t index) {
    const auto it = this->tabViews.begin() + static_cast<std::ptrdiff_t>(index);
    xoj_assert(it->xournal.get() != this->xournal);
    TabView tab = std::move(*it);
    this->tabViews.erase(it);

    tab.xournal.reset();
    this->changingTabs = true;
    gtk_notebook_remove_page(GTK_NOTEBOOK(this->notebook), static_cast<int>(index));
    this->changingTabs = false;
    this->mirrors->changed();
    this->mirrors->queueDraw();
}

XojPageView* MainWindow::findPageView(const PageRef& page) const {
    for (const auto& tab: this->tabViews) {
        for (const auto& pv: tab.xournal->getViewPages()) {
            if (pv->getPage() == page) {
                return pv.get();
            }
        }
    }
    return nullptr;
}

void MainWindow::updateTabTitles() {
    const auto infos = control->getTabs()->list();
    if (infos.size() != this->tabViews.size()) {
        return;  // Called again once the tab is added or removed
    }
    for (size_t i = 0; i < infos.size(); i++) {
        const auto title = (infos[i].changed ? "*" : "") + infos[i].title;
        auto* label = GTK_LABEL(this->tabViews[i].label);
        if (title != gtk_label_get_text(label)) {
            gtk_label_set_text(label, title.c_str());
            // An ellipsized label asks for no width at all
            gtk_label_set_width_chars(label, static_cast<int>(std::min(g_utf8_strlen(title.c_str(), -1), 24L)));
        }
        gtk_widget_set_tooltip_text(GTK_WIDGET(label), infos[i].filepath.empty() ?
                                                               infos[i].title.c_str() :
                                                               char_cast(infos[i].filepath.u8string().c_str()));
    }
#if GTK_MAJOR_VERSION == 4
    // A single document has the whole screen for itself
    gtk_notebook_set_show_tabs(GTK_NOTEBOOK(this->notebook),
                               infos.size() > 1 || !gtk_window_is_fullscreen(GTK_WINDOW(this->window)));
#endif
}

void MainWindow::setGtkTouchscreenScrollingForDeviceMapping() {
    InputDeviceClass touchscreenClass =
            DeviceListHelper::getSourceMapping(GDK_SOURCE_TOUCHSCREEN, this->getControl()->getSettings());

    setGtkTouchscreenScrollingEnabled(touchscreenClass == INPUT_DEVICE_TOUCHSCREEN &&
                                      !control->getSettings()->getTouchDrawingEnabled());
}

void MainWindow::setGtkTouchscreenScrollingEnabled(bool enabled) {
    if (!control->getSettings()->getGtkTouchInertialScrollingEnabled()) {
        enabled = false;
    }
    for (auto& tab: this->tabViews) {
        gtk_scrolled_window_set_kinetic_scrolling(GTK_SCROLLED_WINDOW(tab.window), enabled);
    }
}

auto MainWindow::getLayout() const -> Layout* { return this->xournal->getLayout(); }

auto cancellable_cancel(GCancellable* cancel) -> bool {
    g_cancellable_cancel(cancel);

    g_warning("Timeout... Cancel loading URL");

    return false;
}

#if GTK_MAJOR_VERSION == 3
void MainWindow::dragDataRecived(GtkWidget* widget, GdkDragContext* dragContext, gint x, gint y, GtkSelectionData* data,
                                 guint info, guint time, MainWindow* win) {
    GtkWidget* source = gtk_drag_get_source_widget(dragContext);
    if (source && widget == gtk_widget_get_toplevel(source)) {
        gtk_drag_finish(dragContext, false, false, time);
        return;
    }

    guchar* text = gtk_selection_data_get_text(data);
    if (text) {
        win->control->clipboardPasteText(reinterpret_cast<const char*>(text));

        g_free(text);
        gtk_drag_finish(dragContext, true, false, time);
        return;
    }

    xoj::util::GObjectSPtr<GdkPixbuf> image(gtk_selection_data_get_pixbuf(data), xoj::util::adopt);
    if (image) {
        win->control->clipboardPasteImage(image.get());

        gtk_drag_finish(dragContext, true, false, time);
        return;
    }

    gchar** uris = gtk_selection_data_get_uris(data);
    if (uris) {
        for (int i = 0; uris[i] != nullptr && i < 3; i++) {
            const char* uri = uris[i];

            GCancellable* cancel = g_cancellable_new();
            auto cancelTimeout = g_timeout_add(3000, xoj::util::wrap_for_once_v<cancellable_cancel>, cancel);

            xoj::util::GObjectSPtr<GFile> file(g_file_new_for_uri(uri), xoj::util::adopt);
            GError* err = nullptr;
            GFileInputStream* in = g_file_read(file.get(), cancel, &err);
            if (g_cancellable_is_cancelled(cancel)) {
                continue;
            }

            if (err == nullptr) {
                xoj::util::GObjectSPtr<GdkPixbuf> pixbuf(
                        gdk_pixbuf_new_from_stream(G_INPUT_STREAM(in), cancel, nullptr), xoj::util::adopt);
                if (g_cancellable_is_cancelled(cancel)) {
                    continue;
                }
                g_input_stream_close(G_INPUT_STREAM(in), cancel, nullptr);
                if (g_cancellable_is_cancelled(cancel)) {
                    continue;
                }

                if (pixbuf) {
                    win->control->clipboardPasteImage(pixbuf.get());
                }
            } else {
                g_error_free(err);
            }

            if (!g_cancellable_is_cancelled(cancel)) {
                g_source_remove(cancelTimeout);
            }
            g_object_unref(cancel);
        }

        gtk_drag_finish(dragContext, true, false, time);

        g_strfreev(uris);
    }

    gtk_drag_finish(dragContext, false, false, time);
}
#else
gboolean MainWindow::dragDataRecived(GtkDropTarget*, const GValue* value, double, double, MainWindow* win) {
    if (G_VALUE_HOLDS(value, G_TYPE_STRING)) {
        win->control->clipboardPasteText(g_value_get_string(value));
        return true;
    }

    if (G_VALUE_HOLDS(value, GDK_TYPE_TEXTURE)) {
        auto* texture = GDK_TEXTURE(g_value_get_object(value));
        xoj::util::GObjectSPtr<GdkPixbuf> pixbuf(gdk_pixbuf_get_from_texture(texture), xoj::util::adopt);
        if (pixbuf) {
            win->control->clipboardPasteImage(pixbuf.get());
            return true;
        }
        return false;
    }

    if (G_VALUE_HOLDS(value, GDK_TYPE_FILE_LIST)) {
        auto* files = static_cast<GSList*>(g_value_get_boxed(value));
        int i = 0;
        for (GSList* l = files; l != nullptr && i < 3; l = l->next, i++) {
            auto* file = G_FILE(l->data);

            GCancellable* cancel = g_cancellable_new();
            auto cancelTimeout = g_timeout_add(3000, xoj::util::wrap_for_once_v<cancellable_cancel>, cancel);

            GError* err = nullptr;
            GFileInputStream* in = g_file_read(file, cancel, &err);
            if (g_cancellable_is_cancelled(cancel)) {
                g_object_unref(cancel);
                continue;
            }

            if (err == nullptr) {
                xoj::util::GObjectSPtr<GdkPixbuf> pixbuf(
                        gdk_pixbuf_new_from_stream(G_INPUT_STREAM(in), cancel, nullptr), xoj::util::adopt);
                if (!g_cancellable_is_cancelled(cancel)) {
                    g_input_stream_close(G_INPUT_STREAM(in), cancel, nullptr);
                    if (!g_cancellable_is_cancelled(cancel) && pixbuf) {
                        win->control->clipboardPasteImage(pixbuf.get());
                    }
                }
            } else {
                g_error_free(err);
            }

            if (!g_cancellable_is_cancelled(cancel)) {
                g_source_remove(cancelTimeout);
            }
            g_object_unref(cancel);
        }
        return true;
    }

    return false;
}
#endif

auto MainWindow::getControl() const -> Control* { return control; }

void MainWindow::updateScrollbarPosition() {
    for (auto& tab: this->tabViews) {
        GtkScrolledWindow* scrolledWindow = GTK_SCROLLED_WINDOW(tab.window);

        ScrollbarHideType type = this->getControl()->getSettings()->getScrollbarHideType();

        bool scrollbarOnLeft = control->getSettings()->isScrollbarOnLeft();
        if (scrollbarOnLeft) {
            gtk_scrolled_window_set_placement(scrolledWindow, GTK_CORNER_TOP_RIGHT);
        } else {
            gtk_scrolled_window_set_placement(scrolledWindow, GTK_CORNER_TOP_LEFT);
        }

        gtk_widget_set_visible(gtk_scrolled_window_get_hscrollbar(scrolledWindow), !(type & SCROLLBAR_HIDE_HORIZONTAL));
        gtk_widget_set_visible(gtk_scrolled_window_get_vscrollbar(scrolledWindow), !(type & SCROLLBAR_HIDE_VERTICAL));

        gtk_scrolled_window_set_overlay_scrolling(scrolledWindow,
                                                  !control->getSettings()->isScrollbarFadeoutDisabled());
    }
}

void MainWindow::updateScrollbarSidebarPosition() {
    // Part 1: update scrollbar position
    updateScrollbarPosition();

    // Part 2: update sidebar position
    GtkPaned* paned = GTK_PANED(this->panedContainerWidget.get());

    // Allocation is reset when we switch up the contained elements. Fetch the
    // width here in case we need it afterwards.
    int contentWidth = gtk_widget_get_width(this->boxContainerWidget.get());

    bool sidebarRight = control->getSettings()->isSidebarOnRight();
#if GTK_MAJOR_VERSION == 3
    bool sidebarIsEndChild = gtk_paned_get_child2(paned) == this->sidebarWidget.get();
#else
    bool sidebarIsEndChild = gtk_paned_get_end_child(paned) == this->sidebarWidget.get();
#endif
    if (sidebarRight != sidebarIsEndChild) {
        // switch sidebar and main content
        GtkWidget* sidebar = this->sidebarWidget.get();
        GtkWidget* mainContent = this->sidebarVisible ? this->mainContentWidget.get() : nullptr;
#if GTK_MAJOR_VERSION == 3
        if (this->sidebarVisible) {
            gtk_container_remove(GTK_CONTAINER(paned), sidebar);
            gtk_container_remove(GTK_CONTAINER(paned), mainContent);

            if (sidebarRight) {
                gtk_paned_pack1(paned, mainContent, true, false);
                gtk_paned_pack2(paned, sidebar, false, false);
            } else {
                gtk_paned_pack1(paned, sidebar, false, false);
                gtk_paned_pack2(paned, mainContent, true, false);
            }
        } else {
            // The sidebar is hidden. That means the paned widget only contains the
            // sidebar while the main contents are shown alone in the box container.
            gtk_container_remove(GTK_CONTAINER(paned), sidebar);

            if (sidebarRight) {
                gtk_paned_pack2(paned, sidebar, false, false);
            } else {
                gtk_paned_pack1(paned, sidebar, false, false);
            }
        }
#else
        gtk_paned_set_start_child(paned, nullptr);
        gtk_paned_set_end_child(paned, nullptr);
        if (sidebarRight) {
            gtk_paned_set_start_child(paned, mainContent);
            gtk_paned_set_resize_start_child(paned, true);
            gtk_paned_set_shrink_start_child(paned, false);
            gtk_paned_set_end_child(paned, sidebar);
            gtk_paned_set_resize_end_child(paned, false);
            gtk_paned_set_shrink_end_child(paned, false);
        } else {
            gtk_paned_set_end_child(paned, mainContent);
            gtk_paned_set_resize_end_child(paned, true);
            gtk_paned_set_shrink_end_child(paned, false);
            gtk_paned_set_start_child(paned, sidebar);
            gtk_paned_set_resize_start_child(paned, false);
            gtk_paned_set_shrink_start_child(paned, false);
        }
#endif
    }

    if (this->sidebarVisible) {
        updatePanedPosition(contentWidth);
    }
}

#if GTK_MAJOR_VERSION == 3
auto MainWindow::deleteEventCallback(GtkWidget* widget, GdkEvent* event, Control* control) -> bool {
    control->quit();

    return true;
}
#else
auto MainWindow::closeRequestCallback(GtkWindow* window, Control* control) -> bool {
    control->quit();

    // GDK_EVENT_STOP: control->quit() takes care of actually closing the app (after e.g.
    // prompting to save), so the default close-request handling must not proceed here too.
    return true;
}
#endif

void MainWindow::setSidebarVisible(bool visible) {
    if (!visible && (this->control->getSidebar() != nullptr)) {
        this->control->getSidebar()->saveSize();
    }

    if (visible != this->sidebarVisible) {
        // Due to a GTK bug, we can't just hide the sidebar widget in the GtkPaned.
        // If we do this, we create a dead region where the pane separator was previously.
        // In this region, we can't use the touchscreen to start horizontal strokes.
        // As such:
        if (!visible) {
            // hide sidebar
#if GTK_MAJOR_VERSION == 3
            gtk_container_remove(GTK_CONTAINER(panedContainerWidget.get()), mainContentWidget.get());
#else
            if (control->getSettings()->isSidebarOnRight()) {
                gtk_paned_set_start_child(GTK_PANED(panedContainerWidget.get()), nullptr);
            } else {
                gtk_paned_set_end_child(GTK_PANED(panedContainerWidget.get()), nullptr);
            }
#endif
            gtk_box_remove(GTK_BOX(boxContainerWidget.get()), panedContainerWidget.get());
            gtk_box_append(GTK_BOX(boxContainerWidget.get()), mainContentWidget.get());
            this->sidebarVisible = false;
        } else {
            // show sidebar

            // Allocation is reset when we switch up the contained elements. Fetch the
            // width here in case we need it afterwards.
            int contentWidth = gtk_widget_get_width(boxContainerWidget.get());

            gtk_box_remove(GTK_BOX(boxContainerWidget.get()), mainContentWidget.get());

#if GTK_MAJOR_VERSION == 3
            if (control->getSettings()->isSidebarOnRight()) {
                gtk_paned_pack1(GTK_PANED(panedContainerWidget.get()), mainContentWidget.get(), true, false);
            } else {
                gtk_paned_pack2(GTK_PANED(panedContainerWidget.get()), mainContentWidget.get(), true, false);
            }
#else
            if (control->getSettings()->isSidebarOnRight()) {
                gtk_paned_set_start_child(GTK_PANED(panedContainerWidget.get()), mainContentWidget.get());
            } else {
                gtk_paned_set_end_child(GTK_PANED(panedContainerWidget.get()), mainContentWidget.get());
            }
#endif

            gtk_box_append(GTK_BOX(boxContainerWidget.get()), panedContainerWidget.get());
            this->sidebarVisible = true;

            updatePanedPosition(contentWidth);
        }
    }

    gtk_widget_set_visible(sidebarWidget.get(), visible);
}

/**
 * Invert the position of the paned widget and disconnect from the signal.
 * @param handlerId should be the ID of the signal handler that should be disconnected.
 */
#if GTK_MAJOR_VERSION == 3
static void invertPanedPosition(GtkWidget* widget, GtkAllocation* allocation, gulong* handlerId) {
    int newDividerPos = allocation->width - gtk_paned_get_position(GTK_PANED(widget));
    gtk_paned_set_position(GTK_PANED(widget), newDividerPos);

    // We only need to switch the position once, so disconnect the signal right away.
    g_signal_handler_disconnect(widget, *handlerId);
}
#else
// No generic "size-allocate" signal to observe externally in GTK4 (only the widget-subclass-
// internal vfunc exists, and we don't own GtkPaned's class to override it) - connected to "map"
// instead below, which fires once this widget has undergone its first real layout pass, which is
// what we actually needed to wait for.
static void invertPanedPosition(GtkWidget* widget, gulong* handlerId) {
    int newDividerPos = gtk_widget_get_width(widget) - gtk_paned_get_position(GTK_PANED(widget));
    gtk_paned_set_position(GTK_PANED(widget), newDividerPos);

    // We only need to switch the position once, so disconnect the signal right away.
    g_signal_handler_disconnect(widget, *handlerId);
}
#endif

void MainWindow::updatePanedPosition(int contentWidth) {
    if (!this->control->getSettings()->isSidebarOnRight()) {
        // Sidebar is on the left side.
        gtk_paned_set_position(GTK_PANED(this->panedContainerWidget.get()),
                               this->control->getSettings()->getSidebarWidth());
    } else {
        // Sidebar is on the right side.
        if (contentWidth > 0) {
            int dividerPos = contentWidth - this->control->getSettings()->getSidebarWidth();
            gtk_paned_set_position(GTK_PANED(this->panedContainerWidget.get()), dividerPos);
        } else {
            // Allocation is unkown (window hasn't been shown yet). We have to wait for the signal.
            // Set position as if the sidebar was on the left side, and let the signal handler
            // simply invert the position when the allocation is known.
            gtk_paned_set_position(GTK_PANED(this->panedContainerWidget.get()),
                                   this->control->getSettings()->getSidebarWidth());
            gulong* signal_id = new gulong{};
#if GTK_MAJOR_VERSION == 3
            *signal_id = g_signal_connect_data(
                    this->panedContainerWidget.get(), "size-allocate",
                    xoj::util::wrap_for_g_callback_v<invertPanedPosition>, signal_id,
                    [](gpointer d, GClosure*) { delete reinterpret_cast<gulong*>(d); }, GConnectFlags(0));
#else
            *signal_id = g_signal_connect_data(
                    this->panedContainerWidget.get(), "map", xoj::util::wrap_for_g_callback_v<invertPanedPosition>,
                    signal_id, [](gpointer d, GClosure*) { delete reinterpret_cast<gulong*>(d); }, GConnectFlags(0));
#endif
        }
    }
}

void MainWindow::setToolbarVisible(bool visible) {
    Settings* settings = control->getSettings();

    settings->setToolbarVisible(visible);
    for (auto& w: this->toolbarWidgets) {
#if GTK_MAJOR_VERSION == 3
        bool hasItems = gtk_toolbar_get_n_items(GTK_TOOLBAR(w.get())) != 0;
#else
        bool hasItems = gtk_widget_get_first_child(w.get()) != nullptr;
#endif
        if (!visible || hasItems) {
            gtk_widget_set_visible(w.get(), visible);
        }
    }
}

void MainWindow::setMenubarVisible(bool visible) {
    gtk_application_window_set_show_menubar(GTK_APPLICATION_WINDOW(this->getWindow()), visible);
}

void MainWindow::setMaximized(bool maximized) { this->maximized = maximized; }

auto MainWindow::isMaximized() const -> bool { return this->maximized; }

auto MainWindow::setFullscreen(bool enabled) const -> void {
    if (enabled) {
        gtk_window_fullscreen(GTK_WINDOW(this->getWindow()));
    } else {
        gtk_window_unfullscreen(GTK_WINDOW(this->getWindow()));
    }
}

auto MainWindow::isDarkTheme() const -> bool { return this->darkMode; }

auto MainWindow::getXournal() const -> XournalView* { return xournal; }

auto MainWindow::windowMaximizedCallback(GObject* window, GParamSpec*, MainWindow* win) -> void {
    win->setMaximized(gtk_window_is_maximized(GTK_WINDOW(window)));
}

void MainWindow::toolbarSelected(const std::string& id) {
    const auto& toolbars = toolbar->getModel()->getToolbars();
    auto it = std::find_if(toolbars.begin(), toolbars.end(), [&](const auto& d) { return d->getId() == id; });
    toolbarSelected(it == toolbars.end() ? nullptr : it->get());
}

void MainWindow::toolbarSelected(ToolbarData* d) {
    if (!d || this->selectedToolbar == d) {
        return;
    }

    Settings* settings = control->getSettings();
    settings->setSelectedToolbar(d->getId());

    this->clearToolbar();
    this->loadToolbar(d);
}

auto MainWindow::clearToolbar() -> const ToolbarData* {
    if (this->selectedToolbar != nullptr) {
        for (size_t i = 0; i < TOOLBAR_DEFINITIONS_LEN; i++) {
            ToolMenuHandler::unloadToolbar(this->toolbarWidgets[i].get());
        }

        this->toolbar->freeDynamicToolbarItems();
    }
    return std::exchange(this->selectedToolbar, nullptr);
}

void MainWindow::loadToolbar(ToolbarData* d) {
    this->selectedToolbar = d;

    for (size_t i = 0; i < TOOLBAR_DEFINITIONS_LEN; i++) {
        this->toolbar->load(d, this->toolbarWidgets[i].get(), TOOLBAR_DEFINITIONS[i].propName,
                            TOOLBAR_DEFINITIONS[i].horizontal);
    }

    this->floatingToolbox->flagRecalculateSizeRequired();
}

void MainWindow::reloadToolbars() {
    ToolbarData* d = getSelectedToolbar();
    this->clearToolbar();
    this->toolbarSelected(d);
}

auto MainWindow::getSelectedToolbar() const -> ToolbarData* { return this->selectedToolbar; }

auto MainWindow::getToolbarWidgets() const -> const ToolbarWidgetArray& { return toolbarWidgets; }

#if GTK_MAJOR_VERSION == 3
auto MainWindow::getToolbarName(GtkToolbar* toolbar) const -> const char* {
#else
auto MainWindow::getToolbarName(GtkWidget* toolbar) const -> const char* {
#endif
    for (size_t i = 0; i < TOOLBAR_DEFINITIONS_LEN; i++) {
        if (static_cast<void*>(this->toolbarWidgets[i].get()) == static_cast<void*>(toolbar)) {
            return TOOLBAR_DEFINITIONS[i].propName;
        }
    }

    return "";
}

void MainWindow::setDynamicallyGeneratedSubmenuDisabled(bool disabled) { menubar->setDisabled(disabled); }

void MainWindow::updateToolbarMenu() {
    menubar->getToolbarSelectionSubmenu().update(toolbar.get(), this->selectedToolbar);
}

void MainWindow::createToolbar() {
    toolbarSelected(control->getSettings()->getSelectedToolbar());

    this->control->getScheduler()->unblockRerenderZoom();
}

void MainWindow::updatePageNumbers(size_t page, size_t pagecount, size_t pdfpage) {
    toolbar->setPageInfo(page, pagecount, pdfpage);
}

auto MainWindow::getMenubar() const -> Menubar* { return menubar.get(); }

void MainWindow::show(GtkWindow* parent) { gtk_widget_show(this->window); }

void MainWindow::setUndoDescription(const string& description) { menubar->setUndoDescription(description); }

void MainWindow::setRedoDescription(const string& description) { menubar->setRedoDescription(description); }

auto MainWindow::getToolbarModel() const -> ToolbarModel* { return this->toolbar->getModel(); }

auto MainWindow::getToolMenuHandler() const -> ToolMenuHandler* { return this->toolbar.get(); }

void MainWindow::loadMainCSS(GladeSearchpath* gladeSearchPath, const gchar* cssFilename) {
    auto filepath = gladeSearchPath->findFile("", cssFilename);
    xoj::util::GObjectSPtr<GtkCssProvider> provider(gtk_css_provider_new(), xoj::util::adopt);
#if GTK_MAJOR_VERSION == 3
    gtk_css_provider_load_from_path(provider.get(), char_cast(filepath.u8string().c_str()), nullptr);
    gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(provider.get()),
                                              GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
#else
    // GTK4 drops the GError** out-param (parse errors are reported via a "parsing-error" signal
    // instead) and GdkScreen->GdkDisplay for the provider-for-* function.
    gtk_css_provider_load_from_path(provider.get(), char_cast(filepath.u8string().c_str()));
    gtk_style_context_add_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(provider.get()),
                                               GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
#endif
}

PdfFloatingToolbox* MainWindow::getPdfToolbox() const { return this->pdfFloatingToolBox.get(); }

FloatingToolbox* MainWindow::getFloatingToolbox() const { return this->floatingToolbox.get(); }

void MainWindow::setDPI() const {
    if (auto dpi = this->getControl()->getSettings()->getDisplayDpi(); dpi == -1) {
        auto res = xoj::util::gtk::getWidgetDPI(this->window);
        this->getControl()->getZoomControl()->setZoom100Value(res.value_or(Util::DPI_NORMALIZATION_FACTOR) /
                                                              Util::DPI_NORMALIZATION_FACTOR);
    } else {
        this->getControl()->getZoomControl()->setZoom100Value(dpi / Util::DPI_NORMALIZATION_FACTOR);
    }
}
