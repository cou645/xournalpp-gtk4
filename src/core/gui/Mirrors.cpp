#include "Mirrors.h"

#include <algorithm>   // for find_if, rotate, any_of
#include <functional>  // for function
#include <string>      // for string
#include <utility>     // for exchange, move

#include "control/Control.h"                       // for Control
#include "control/settings/Settings.h"             // for Settings
#include "control/tools/ImageSizeSelection.h"      // for ImageSizeSelection
#include "gui/Layout.h"                            // for Layout
#include "gui/MirrorWindow.h"                      // for MirrorWindow
#include "gui/PageView.h"                          // for XojPageView
#include "gui/XournalView.h"                       // for XournalView
#include "model/XojPage.h"                         // for XojPage
#include "util/Range.h"                            // for Range
#include "util/Rectangle.h"                        // for Rectangle
#include "util/XojMsgBox.h"                        // for XojMsgBox
#include "util/glib_casts.h"                       // for closure_notify_cb
#include "util/gtk4_helper.h"                      // for gtk_window_destroy
#include "util/i18n.h"                             // for _
#include "util/safe_casts.h"                       // for round_cast
#include "view/overlays/ImageSizeSelectionView.h"  // for ImageSizeSelectionView

constexpr double MIN_AREA_SIZE = 10;  ///< In page coordinates. Anything smaller is considered a tap
constexpr int MAX_MIRRORS = 4;        ///< Every mirror slows drawing down a bit

Mirrors::Mirrors() = default;

void Mirrors::setView(XournalView* newView) {
    this->view = newView;
    for (auto& m: this->mirrors) {
        m->setView(newView);
    }
    changed();
    queueDraw();
}

Mirrors::~Mirrors() {
    if (this->listUpdate) {
        g_source_remove(this->listUpdate);
    }
    if (this->list) {
        gtk_window_destroy(GTK_WINDOW(this->list));
    }
}

/* Commands */

void Mirrors::execute(Command command) {
    MirrorWindow* mirror = front();
    switch (command) {
        case PICK:
            this->picking = true;
            this->pickForNewMirror = false;
            this->pickForPresenter = false;
            break;
        case ADD:
            this->picking = true;
            this->pickForNewMirror = true;
            this->pickForPresenter = false;
            break;
        case PRESENTER:
            this->picking = true;
            this->pickForNewMirror = false;
            this->pickForPresenter = true;
            break;
        case NEXT:
            if (mirror) {
                // Cycle by number: the order of the windows changes all the time
                int number = mirror->getNumber();
                do {
                    number = number % MAX_MIRRORS + 1;
                } while (!find(number));
                toFront(find(number));
            }
            break;
        case FOLLOW:
            if (!mirror) {
                mirror = add();
            }
            mirror->toggleFollow();
            break;
        case FREEZE:
            if (mirror) {
                mirror->toggleFreeze();
            }
            break;
        case FULLSCREEN:
            if (mirror) {
                mirror->toggleFullscreen();
            }
            break;
        case CLOSE:
            if (mirror) {
                close(mirror);
            }
            break;
        case LIST:
            showList();
            break;
    }
}

MirrorWindow* Mirrors::front() const { return this->mirrors.empty() ? nullptr : this->mirrors.back().get(); }

MirrorWindow* Mirrors::find(int number) const {
    auto it = std::find_if(this->mirrors.begin(), this->mirrors.end(),
                           [number](auto& m) { return m->getNumber() == number; });
    return it == this->mirrors.end() ? nullptr : it->get();
}

MirrorWindow* Mirrors::add(bool inPresenter) {
    for (int number = 1; number <= MAX_MIRRORS; number++) {
        if (!find(number)) {
            this->mirrors.emplace_back(std::make_unique<MirrorWindow>(this->view, this, number, inPresenter));
            return front();
        }
    }
    XojMsgBox::showErrorToUser(this->view->getControl()->getGtkWindow(),
                               _("All the mirrors are in use already. Close one first."));
    return nullptr;
}

void Mirrors::close(MirrorWindow* mirror) {
    auto it = std::find_if(this->mirrors.begin(), this->mirrors.end(), [mirror](auto& m) { return m.get() == mirror; });
    if (it != this->mirrors.end()) {
        auto closing = std::move(*it);  // Destroying the window may activate another mirror: be done with the vector
        this->mirrors.erase(it);
        closing.reset();
        changed();
    }
}

void Mirrors::activated(MirrorWindow* mirror) {
    auto it = std::find_if(this->mirrors.begin(), this->mirrors.end(), [mirror](auto& m) { return m.get() == mirror; });
    if (it != this->mirrors.end() && it + 1 != this->mirrors.end()) {
        std::rotate(it, it + 1, this->mirrors.end());
        changed();
    }
}

void Mirrors::toFront(MirrorWindow* mirror) {
    activated(mirror);
    mirror->present();
}

void Mirrors::moveLayer(MirrorWindow* mirror, bool up) {
    auto it = std::find_if(this->mirrors.begin(), this->mirrors.end(), [mirror](auto& m) { return m.get() == mirror; });
    if (up ? it + 1 == this->mirrors.end() : it == this->mirrors.begin()) {
        return;
    }
    std::iter_swap(it, up ? it + 1 : it - 1);
    // GTK can only put a window on top of all others
    for (auto& m: this->mirrors) {
        m->present();
    }
    changed();
}

GdkMonitor* Mirrors::chooseMonitor(const MirrorWindow* mirror) const {
    GtkWidget* canvas = this->view->getWidget();
    GdkDisplay* display = gtk_widget_get_display(canvas);
#if GTK_MAJOR_VERSION == 3
    GdkMonitor* current = gdk_display_get_monitor_at_window(display, gtk_widget_get_window(canvas));
#else
    GdkMonitor* current =
            gdk_display_get_monitor_at_surface(display, gtk_native_get_surface(gtk_widget_get_native(canvas)));
#endif
    GdkMonitor* other = nullptr;
    for (GdkMonitor* monitor: MirrorWindow::getMonitors(display)) {
        if (monitor == current) {
            continue;
        }
        const bool used = std::any_of(this->mirrors.begin(), this->mirrors.end(), [&](auto& m) {
            return m.get() != mirror && m->getMonitor() == monitor;
        });
        if (!used) {
            return monitor;
        }
        other = other ? other : monitor;
    }
    return other ? other : current;
}

/* Picking the area */

bool Mirrors::isPicking() const { return this->picking; }

void Mirrors::pickStart(const void* source, xoj::util::Point<double> pos) {
    if (this->pickSource && this->pickSource != source) {
        return;
    }
    if (this->pickSelection) {
        // The previous drag was interrupted, e.g. by a second finger
        this->pickSelection->finalize();
        this->pickSelection.reset();
    }

    auto* pv = this->view->getLayout()->getPageViewAt(round_cast<int>(pos.x), round_cast<int>(pos.y));
    if (!pv) {
        return;
    }
    auto pagePos = pv->getPixelPosition();
    const double zoom = this->view->getZoom();
    this->pickSource = source;
    this->pickPage = pv->getPage();
    this->pickSelection =
            std::make_unique<ImageSizeSelection>((pos.x - pagePos.x) / zoom, (pos.y - pagePos.y) / zoom);
    pv->addOverlayView(std::make_unique<xoj::view::ImageSizeSelectionView>(
            this->pickSelection.get(), pv, this->view->getControl()->getSettings()->getSelectionColor()));
}

bool Mirrors::pickMotion(const void* source, xoj::util::Point<double> pos) {
    if (!this->pickSelection || this->pickSource != source) {
        return false;
    }
    for (auto& pv: this->view->getViewPages()) {
        if (pv->getPage() == this->pickPage) {
            auto pagePos = pv->getPixelPosition();
            const double zoom = this->view->getZoom();
            this->pickSelection->updatePosition((pos.x - pagePos.x) / zoom, (pos.y - pagePos.y) / zoom);
        }
    }
    return true;
}

bool Mirrors::pickEnd(const void* source) {
    if (!this->pickSelection || this->pickSource != source) {
        return false;
    }
    Range picked(this->pickSelection->getSelectedSpace());
    picked = picked.intersect(Range(0, 0, this->pickPage->getWidth(), this->pickPage->getHeight()));
    this->pickSelection->finalize();
    this->pickSelection.reset();
    this->pickSource = nullptr;
    this->picking = false;
    const PageRef page = std::exchange(this->pickPage, nullptr);

    const bool tapped = !picked.isValid() || picked.getWidth() < MIN_AREA_SIZE || picked.getHeight() < MIN_AREA_SIZE;
    if (this->pickForPresenter) {
        if (tapped) {
            picked = Range(0, 0, page->getWidth(), page->getHeight());
        }
        auto it = std::find_if(this->mirrors.begin(), this->mirrors.end(), [](auto& m) { return m->isInPresenter(); });
        if (auto* mirror = it == this->mirrors.end() ? add(true) : it->get(); mirror) {
            mirror->showArea(page, picked);
        }
        return true;
    }

    MirrorWindow* previous = front();
    if (tapped && !(this->pickForNewMirror && previous)) {
        return true;
    }

    MirrorWindow* mirror = this->pickForNewMirror || !previous ? add() : previous;
    if (mirror && tapped) {
        mirror->showSameAs(*previous);
    } else if (mirror) {
        mirror->showArea(page, picked);
    }
    return true;
}

/* Changes on the pages */

void Mirrors::invalidate(const PageRef& page, const Range& range) {
    for (auto& m: this->mirrors) {
        m->invalidate(page, range);
    }
}

void Mirrors::invalidate(const PageRef& page) {
    for (auto& m: this->mirrors) {
        m->invalidate(page);
    }
}

void Mirrors::queueDraw() {
    for (auto& m: this->mirrors) {
        m->queueDraw();
    }
}

void Mirrors::canvasDrawn() {
    for (auto& m: this->mirrors) {
        m->canvasDrawn();
    }
}

void Mirrors::drawOutlines(cairo_t* cr, const PageRef& page) const {
    for (auto& m: this->mirrors) {
        m->drawOutline(cr, page, m.get() == front());
    }
}

/* The list */

void Mirrors::changed() {
    if (GtkWidget* canvas = this->view ? this->view->getWidget() : nullptr; canvas) {  // null if the main window is being closed
        gtk_widget_queue_draw(canvas);
    }
    if (this->list && !this->listUpdate) {
        // Not right now: we may be in a callback of one of the widgets of the list
        this->listUpdate = g_idle_add(
                +[](gpointer d) -> gboolean {
                    auto* self = static_cast<Mirrors*>(d);
                    self->listUpdate = 0;
                    if (self->list) {
                        self->fillList();
                    }
                    return G_SOURCE_REMOVE;
                },
                this);
    }
}

void Mirrors::showList() {
    if (!this->list) {
#if GTK_MAJOR_VERSION == 3
        this->list = gtk_window_new(GTK_WINDOW_TOPLEVEL);
#else
        this->list = gtk_window_new();
#endif
        gtk_window_set_title(GTK_WINDOW(this->list), _("Mirrors"));
        gtk_window_set_resizable(GTK_WINDOW(this->list), false);
        // Keeps the list next to the main window, not on the projector
        gtk_window_set_transient_for(GTK_WINDOW(this->list), this->view->getControl()->getGtkWindow());
        MirrorWindow::shareShortcuts(GTK_WINDOW(this->list), this->view);
        g_object_add_weak_pointer(G_OBJECT(this->list), reinterpret_cast<gpointer*>(&this->list));

        // Closing the list disconnects this. The list is destroyed before `this`.
        GdkDisplay* display = gtk_widget_get_display(this->list);
#if GTK_MAJOR_VERSION == 3
        for (const char* signal: {"monitor-added", "monitor-removed"}) {
            g_signal_connect_object(display, signal, G_CALLBACK(+[](GtkWidget* list, GdkMonitor*, GdkDisplay*) {
                                        static_cast<Mirrors*>(g_object_get_data(G_OBJECT(list), "mirrors"))->changed();
                                    }),
                                    this->list, G_CONNECT_SWAPPED);
        }
#else
        g_signal_connect_object(
                gdk_display_get_monitors(display), "items-changed",
                G_CALLBACK(+[](GtkWidget* list, guint, guint, guint, GListModel*) {
                    static_cast<Mirrors*>(g_object_get_data(G_OBJECT(list), "mirrors"))->changed();
                }),
                this->list, G_CONNECT_SWAPPED);
#endif
        g_object_set_data(G_OBJECT(this->list), "mirrors", this);
        fillList();
    }
    gtk_window_present(GTK_WINDOW(this->list));
}

/// Connect a signal having no other parameter than the widget
static void onSignal(GtkWidget* widget, const char* signal, std::function<void()> callback) {
    using Callback = std::function<void()>;
    g_signal_connect_data(
            widget, signal, G_CALLBACK(+[](GtkWidget*, gpointer d) { (*static_cast<Callback*>(d))(); }),
            new Callback(std::move(callback)), xoj::util::closure_notify_cb<Callback>, GConnectFlags(0));
}

void Mirrors::fillList() {
    GtkWidget* grid = gtk_grid_new();
    gtk_grid_set_column_spacing(GTK_GRID(grid), 8);
    gtk_grid_set_row_spacing(GTK_GRID(grid), 6);
    gtk_widget_set_margin_start(grid, 12);
    gtk_widget_set_margin_end(grid, 12);
    gtk_widget_set_margin_top(grid, 12);
    gtk_widget_set_margin_bottom(grid, 12);

    auto monitors = MirrorWindow::getMonitors(gtk_widget_get_display(this->list));

    int row = 0;
    for (auto it = this->mirrors.rbegin(); it != this->mirrors.rend(); ++it, ++row) {  // Front first, as for layers
        MirrorWindow* m = it->get();
        const int number = m->getNumber();
        // The callbacks look the mirror up, in case it has been closed in between
        auto on = [&](GtkWidget* widget, const char* signal, std::function<void(MirrorWindow*)> f) {
            onSignal(widget, signal, [this, number, f = std::move(f)]() {
                if (auto* mirror = find(number); mirror) {
                    f(mirror);
                }
            });
        };
        int column = 0;
        auto attach = [&](GtkWidget* widget) { gtk_grid_attach(GTK_GRID(grid), widget, column++, row, 1, 1); };

        GtkWidget* name = gtk_label_new(nullptr);
        const std::string title = std::to_string(number) + "  " + m->getDescription();
        char* markup = g_markup_printf_escaped(row == 0 ? "<span foreground='%s'>\u25A0</span> <b>%s</b>" :
                                                          "<span foreground='%s'>\u25A0</span> %s",
                                               Util::rgb_to_hex_string(m->getColor()).c_str(), title.c_str());
        gtk_label_set_markup(GTK_LABEL(name), markup);
        g_free(markup);
        gtk_widget_set_halign(name, GTK_ALIGN_START);
        attach(name);

        // Keeps its place in the grid, but there is no window to move
        GtkWidget* place = gtk_combo_box_text_new();
        gtk_widget_set_sensitive(place, !m->isInPresenter());
        gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(place), m->isInPresenter() ? "Kameleon Presenter" : _("Window"));
        int active = m->getMonitor() ? -1 : 0;
        for (size_t i = 0; i < monitors.size(); i++) {
            const char* model = MirrorWindow::getMonitorName(monitors[i]);
            const std::string label = std::string(_("Display")) + " " + std::to_string(i + 1) +
                                      (model ? std::string(" (") + model + ")" : "");
            gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(place), label.c_str());
            if (monitors[i] == m->getMonitor()) {
                active = static_cast<int>(i) + 1;
            }
        }
        gtk_combo_box_set_active(GTK_COMBO_BOX(place), active);
        gtk_widget_set_tooltip_text(place, _("Show in a window, or fullscreen on a display"));
        on(place, "changed", [place](MirrorWindow* mirror) {
            const int choice = gtk_combo_box_get_active(GTK_COMBO_BOX(place));
            auto available = MirrorWindow::getMonitors(gtk_widget_get_display(place));
            if (choice == 0) {
                mirror->leaveFullscreen();
            } else if (choice > 0 && static_cast<size_t>(choice) <= available.size()) {
                mirror->enterFullscreen(available[static_cast<size_t>(choice) - 1]);
            }
        });
        attach(place);

        auto check = [&](const char* label, bool state, void (MirrorWindow::*toggle)()) {
            GtkWidget* button = gtk_check_button_new_with_label(label);
            gtk_check_button_set_active(GTK_CHECK_BUTTON(button), state);
            on(button, "toggled", [toggle](MirrorWindow* mirror) { (mirror->*toggle)(); });
            attach(button);
        };
        check(_("Freeze"), m->isFrozen(), &MirrorWindow::toggleFreeze);
        check(_("Follow my view"), m->isFollowing(), &MirrorWindow::toggleFollow);

        auto button = [&](const char* label, const char* tooltip, bool sensitive,
                          std::function<void(MirrorWindow*)> f) {
            GtkWidget* b = gtk_button_new_with_label(label);
            gtk_widget_set_tooltip_text(b, tooltip);
            gtk_widget_set_sensitive(b, sensitive);
            on(b, "clicked", std::move(f));
            attach(b);
        };
        auto move = [this](bool up) {
            return [this, up](MirrorWindow* mirror) {
                moveLayer(mirror, up);
                gtk_window_present(GTK_WINDOW(this->list));  // Stay reachable
            };
        };
        button("\u25B2", _("Layer up"), row > 0, move(true));
        button("\u25BC", _("Layer down"), it + 1 != this->mirrors.rend(), move(false));
        button("\u2715", _("Close this mirror"), true, [this](MirrorWindow* mirror) { close(mirror); });
    }

    if (row == 0) {
        gtk_grid_attach(GTK_GRID(grid), gtk_label_new(_("No mirror is open")), 0, row++, 7, 1);
    }

    GtkWidget* addButton = gtk_button_new_with_label(_("Add a mirror: then drag an area on the page"));
    gtk_widget_set_sensitive(addButton, this->mirrors.size() < MAX_MIRRORS);
    onSignal(addButton, "clicked", [this]() { execute(ADD); });
    gtk_grid_attach(GTK_GRID(grid), addButton, 0, row, 7, 1);

#if GTK_MAJOR_VERSION == 3
    if (GtkWidget* old = gtk_bin_get_child(GTK_BIN(this->list)); old) {
        gtk_container_remove(GTK_CONTAINER(this->list), old);
    }
    gtk_container_add(GTK_CONTAINER(this->list), grid);
    gtk_widget_show_all(grid);
#else
    gtk_window_set_child(GTK_WINDOW(this->list), grid);
#endif
}
