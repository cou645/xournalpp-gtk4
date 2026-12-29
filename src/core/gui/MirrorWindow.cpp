#include "MirrorWindow.h"

#include <algorithm>     // for min, max, find
#include <cmath>         // for floor, ceil, round
#include <cstdint>       // for uint32_t
#include <cstdio>        // for fdopen, fwrite, fclose
#include <iterator>      // for distance, size
#include <shared_mutex>  // for shared_lock

#include <fcntl.h>        // for O_CREAT
#include <glib/gstdio.h>  // for g_open, g_rename, g_remove

#include "control/Control.h"                       // for Control
#include "control/settings/Settings.h"             // for Settings
#include "control/tools/EditSelection.h"           // for EditSelection
#include "gui/Layout.h"                            // for Layout
#include "gui/MainWindow.h"
#include "control/PdfCache.h"
#include "gui/Mirrors.h"                           // for Mirrors
#include "gui/PageView.h"                          // for XojPageView
#include "gui/XournalView.h"                       // for XournalView
#include "model/Document.h"                        // for Document
#include "model/XojPage.h"                         // for XojPage
#include "util/Color.h"                            // for cairo_set_source_rgbi
#include "util/Rectangle.h"                        // for Rectangle
#include "util/gtk4_helper.h"                      // for gtk_window_destroy, gtk_drawing_area_set_draw_func
#include "util/i18n.h"                             // for _
#include "util/safe_casts.h"                       // for round_cast, as_unsigned
#include "view/DocumentView.h"                     // for DocumentView
#include "view/background/BackgroundFlags.h"       // for BackgroundFlags

constexpr int DEFAULT_WINDOW_SIZE = 800;

/// Distinguishable with any kind of color vision (Okabe-Ito palette)
constexpr Color COLORS[] = {Color(0xffd55e00U), Color(0xff0072b2U), Color(0xff009e73U), Color(0xffcc79a7U)};

/// Kameleon Presenter shows the picture on a stage of about this size
constexpr int PRESENTER_WIDTH = 1920;
constexpr int PRESENTER_HEIGHT = 1080;
constexpr guint PRESENTER_INTERVAL_MS = 40;

/// Read by XournalMirrorBox in Kameleon Presenter (kp_media.py). In memory, and private to the user, on Linux.
/// shortcut: a single file, so one Xournal++ at a time. Put the pid in its name if several are to be on stage.
static std::string presenterFile() { return std::string(g_get_user_runtime_dir()) + "/xournalpp-mirror.raw"; }

MirrorWindow::MirrorWindow(XournalView* view, Mirrors* owner, int number, bool inPresenter):
        view(view), owner(owner), number(number), inPresenter(inPresenter) {}

MirrorWindow::~MirrorWindow() {
    if (this->inPresenter) {
        g_remove(presenterFile().c_str());
    }
    if (this->window) {
        g_signal_handlers_disconnect_by_data(this->window, this);
        gtk_window_destroy(GTK_WINDOW(this->window));
    }
}

int MirrorWindow::getNumber() const { return this->number; }

Color MirrorWindow::getColor() const { return COLORS[as_unsigned(this->number - 1) % std::size(COLORS)]; }

bool MirrorWindow::isFrozen() const { return static_cast<bool>(this->frozen); }

bool MirrorWindow::isFollowing() const { return this->follow; }

bool MirrorWindow::isInPresenter() const { return this->inPresenter; }

const GdkMonitor* MirrorWindow::getMonitor() const { return this->monitor; }

std::string MirrorWindow::getDescription() const {
    if (this->follow) {
        return _("My view");
    }
    auto* pageView = findView(this->page);
    if (!pageView) {
        return _("Deleted page");
    }
    const auto& pages = pageView->getXournal()->getViewPages();
    auto it = std::find_if(pages.begin(), pages.end(), [&](auto& pv) { return pv.get() == pageView; });
    return std::string(_("Page")) + " " + std::to_string(std::distance(pages.begin(), it) + 1) +
           (pageView->getXournal()->isParked() ? std::string(" (") + _("other tab") + ")" : "");
}

/* The window */

std::vector<GdkMonitor*> MirrorWindow::getMonitors(GdkDisplay* display) {
    std::vector<GdkMonitor*> res;
#if GTK_MAJOR_VERSION == 3
    for (int i = 0; i < gdk_display_get_n_monitors(display); i++) {
        res.emplace_back(gdk_display_get_monitor(display, i));
    }
#else
    GListModel* monitors = gdk_display_get_monitors(display);
    for (guint i = 0; i < g_list_model_get_n_items(monitors); i++) {
        auto* m = GDK_MONITOR(g_list_model_get_item(monitors, i));
        g_object_unref(m);  // The list keeps its own reference
        res.emplace_back(m);
    }
#endif
    return res;
}

const char* MirrorWindow::getMonitorName(GdkMonitor* monitor) {
#if GTK_MAJOR_VERSION == 3
    return gdk_monitor_get_model(monitor);
#else
    return gdk_monitor_get_connector(monitor);
#endif
}

void MirrorWindow::shareShortcuts(GtkWindow* window, XournalView* view) {
    auto* mainWindow = GTK_WINDOW(gtk_widget_get_root(view->getWidget()));
    gtk_window_set_application(window, gtk_window_get_application(mainWindow));
    gtk_widget_insert_action_group(GTK_WIDGET(window), "win", G_ACTION_GROUP(mainWindow));
}

void MirrorWindow::open(double width, double height) {
    this->owner->changed();
    if (this->window || this->inPresenter) {
        queueDraw();
        return;
    }

#if GTK_MAJOR_VERSION == 3
    this->window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
#else
    this->window = gtk_window_new();
#endif
    gtk_window_set_title(GTK_WINDOW(this->window), (std::string(_("Xournal++ Mirror")) + " " + std::to_string(this->number)).c_str());
    shareShortcuts(GTK_WINDOW(this->window), this->view);

    const double scale = DEFAULT_WINDOW_SIZE / std::max(width, height);
    gtk_window_set_default_size(GTK_WINDOW(this->window), std::max(1, round_cast<int>(width * scale)),
                                std::max(1, round_cast<int>(height * scale)));

    this->area = gtk_drawing_area_new();
    gtk_drawing_area_set_draw_func(
            GTK_DRAWING_AREA(this->area),
            +[](GtkDrawingArea*, cairo_t* cr, int width, int height, gpointer self) {
                static_cast<MirrorWindow*>(self)->draw(cr, width, height);
            },
            this, nullptr);

    auto onKey = +[](GtkEventControllerKey*, guint keyval, guint, GdkModifierType, gpointer d) -> gboolean {
        auto* self = static_cast<MirrorWindow*>(d);
        if (keyval == GDK_KEY_F11 || (keyval == GDK_KEY_Escape && self->fullscreen)) {
            self->toggleFullscreen();
            return true;
        }
        return false;
    };

#if GTK_MAJOR_VERSION == 3
    gtk_container_add(GTK_CONTAINER(this->window), this->area);
    GtkEventController* keys = gtk_event_controller_key_new(this->window);
    g_object_weak_ref(
            G_OBJECT(this->window), +[](gpointer c, GObject*) { g_object_unref(c); }, keys);
    g_signal_connect(this->window, "delete-event", G_CALLBACK(+[](GtkWidget*, GdkEvent*, gpointer self) -> gboolean {
                         auto* mirror = static_cast<MirrorWindow*>(self);
                         mirror->owner->close(mirror);  // Deletes the mirror
                         return true;
                     }),
                     this);
#else
    gtk_window_set_child(GTK_WINDOW(this->window), this->area);
    GtkEventController* keys = gtk_event_controller_key_new();
    gtk_widget_add_controller(this->window, keys);
    g_signal_connect(this->window, "close-request", G_CALLBACK(+[](GtkWindow*, gpointer self) -> gboolean {
                         auto* mirror = static_cast<MirrorWindow*>(self);
                         mirror->owner->close(mirror);  // Deletes the mirror
                         return true;
                     }),
                     this);
#endif
    g_signal_connect(keys, "key-pressed", G_CALLBACK(onKey), this);

    g_signal_connect(this->window, "notify::is-active", G_CALLBACK(+[](GtkWindow* w, GParamSpec*, gpointer d) {
                         if (gtk_window_is_active(w)) {
                             auto* self = static_cast<MirrorWindow*>(d);
                             self->owner->activated(self);
                         }
                     }),
                     this);

    // Go straight to the projector if there is one. Keep a plain window otherwise.
    GtkWidget* canvas = this->view->getWidget();
#if GTK_MAJOR_VERSION == 3
    gtk_widget_show_all(this->window);
#endif
    if (getMonitors(gtk_widget_get_display(canvas)).size() > 1) {
        toggleFullscreen();
    }
    present();
}

void MirrorWindow::present() {
    if (this->window) {
        gtk_window_present(GTK_WINDOW(this->window));
    }
}

void MirrorWindow::enterFullscreen(GdkMonitor* target) {
    this->fullscreen = true;
    this->monitor = target;
    if (!target) {
        gtk_window_fullscreen(GTK_WINDOW(this->window));
    } else {
#if GTK_MAJOR_VERSION == 3
        auto monitors = getMonitors(gtk_widget_get_display(this->window));
        auto index = std::distance(monitors.begin(), std::find(monitors.begin(), monitors.end(), target));
        gtk_window_fullscreen_on_monitor(GTK_WINDOW(this->window), gtk_widget_get_screen(this->window),
                                         static_cast<int>(index));
#else
        gtk_window_fullscreen_on_monitor(GTK_WINDOW(this->window), target);
#endif
    }
    this->owner->changed();
}

void MirrorWindow::leaveFullscreen() {
    this->fullscreen = false;
    this->monitor = nullptr;
    gtk_window_unfullscreen(GTK_WINDOW(this->window));
    this->owner->changed();
}

void MirrorWindow::toggleFullscreen() {
    if (!this->window) {
        return;
    }
    if (this->fullscreen) {
        leaveFullscreen();
    } else {
        enterFullscreen(this->owner->chooseMonitor(this));
    }
}

void MirrorWindow::showArea(const PageRef& page, const Range& region) {
    this->page = page;
    this->region = region;
    this->buffer.reset();
    this->frozen.reset();
    this->follow = false;
    open(region.getWidth(), region.getHeight());
}

void MirrorWindow::showSameAs(const MirrorWindow& other) {
    if (other.page) {
        showArea(other.page, other.region);
    }
    if (other.follow) {
        toggleFollow();
    }
}

void MirrorWindow::toggleFollow() {
    if (this->follow && !this->page) {
        this->owner->close(this);  // Deletes this
        return;
    }
    this->follow = !this->follow;
    this->frozen.reset();
    auto visible = this->view->getLayout()->getVisibleRect();
    open(visible.width, visible.height);
}

void MirrorWindow::toggleFreeze() {
    if (this->frozen) {
        this->frozen.reset();
    } else {
        this->frozen = takePicture();
    }
    if (this->window) {
        gtk_widget_queue_draw(this->area);
    } else {
        queueDraw();
    }
    this->owner->changed();
}

xoj::util::CairoSurfaceSPtr MirrorWindow::takePicture() {
    int dpiScaling = 1;
    int width = PRESENTER_WIDTH;
    int height = PRESENTER_HEIGHT;
    if (this->window) {
        dpiScaling = gtk_widget_get_scale_factor(this->area);
        width = gtk_widget_get_allocated_width(this->area);
        height = gtk_widget_get_allocated_height(this->area);
    } else {
        // Only the area itself: the stage shows through around it
        const Range shown = this->follow ? Range(this->view->getLayout()->getVisibleRect()) : this->region;
        if (shown.getWidth() > 0 && shown.getHeight() > 0) {
            const double scale = std::min(width / shown.getWidth(), height / shown.getHeight());
            width = std::max(1, round_cast<int>(shown.getWidth() * scale));
            height = std::max(1, round_cast<int>(shown.getHeight() * scale));
        }
    }
    xoj::util::CairoSurfaceSPtr surface(
            cairo_image_surface_create(CAIRO_FORMAT_RGB24, width * dpiScaling, height * dpiScaling), xoj::util::adopt);
    cairo_surface_set_device_scale(surface.get(), dpiScaling, dpiScaling);
    xoj::util::CairoSPtr cr(cairo_create(surface.get()), xoj::util::adopt);
    drawLive(cr.get(), width, height);
    return surface;
}

void MirrorWindow::sendToPresenter() {
    auto surface = takePicture();
    cairo_surface_flush(surface.get());
    const auto stride = static_cast<uint32_t>(cairo_image_surface_get_stride(surface.get()));
    const auto height = static_cast<uint32_t>(cairo_image_surface_get_height(surface.get()));
    const uint32_t header[] = {0x314d5058U,  // "XPM1"
                               static_cast<uint32_t>(cairo_image_surface_get_width(surface.get())), height, stride};

    // Written aside then renamed: the reader never sees half a picture
    const std::string file = presenterFile();
    const std::string part = file + ".part";
    // "::" as g_open may be a macro for open(), which is also a method here
    const int fd = ::g_open(part.c_str(), O_CREAT | O_TRUNC | O_WRONLY, 0600);
    FILE* out = fd < 0 ? nullptr : fdopen(fd, "wb");
    if (!out) {
        g_warning("Mirror: cannot write to %s", part.c_str());
        return;
    }
    const size_t size = static_cast<size_t>(stride) * height;
    const bool written = std::fwrite(header, sizeof(header), 1, out) == 1 &&
                         std::fwrite(cairo_image_surface_get_data(surface.get()), 1, size, out) == size;
    if (std::fclose(out) != 0 || !written || g_rename(part.c_str(), file.c_str()) != 0) {
        g_warning("Mirror: cannot write to %s", file.c_str());
        g_remove(part.c_str());
    }
}

/* Rendering */

XojPageView* MirrorWindow::findView(const PageRef& p) const {
    return this->view->getControl()->getWindow()->findPageView(p);
}

void MirrorWindow::invalidate(const PageRef& p, const Range& range) {
    if (p == this->page) {
        this->dirty = this->dirty.unite(range);
        queueDraw();
    }
}

void MirrorWindow::invalidate(const PageRef& p) {
    if (p == this->page) {
        this->buffer.reset();
        queueDraw();
    }
}

void MirrorWindow::queueDraw() {
    if (this->inPresenter && !this->frozen && !this->sendTimer) {
        this->sendTimer = g_timeout_add(
                PRESENTER_INTERVAL_MS, +[](gpointer d) -> gboolean {
                    auto* self = static_cast<MirrorWindow*>(d);
                    self->sendTimer.consume();
                    if (!self->frozen) {
                        self->sendToPresenter();
                    }
                    return G_SOURCE_REMOVE;
                },
                this);
    }
    if (this->window && !this->frozen) {
        gtk_widget_queue_draw(this->area);
    }
}

void MirrorWindow::canvasDrawn() {
    if (this->follow) {
        queueDraw();
    }
}

void MirrorWindow::drawOutline(cairo_t* cr, const PageRef& p, bool isFront) const {
    if (this->follow || p != this->page) {
        return;
    }
    const double pixel = 1. / this->view->getZoom();
    // Around the area, so that nothing in there is hidden. Mirrors of the same area are nested.
    const double margin = (4 * this->number - 2) * pixel;
    xoj::util::CairoSaveGuard guard(cr);
    Util::cairo_set_source_rgbi(cr, getColor());
    cairo_rectangle(cr, this->region.minX - margin, this->region.minY - margin, this->region.getWidth() + 2 * margin,
                    this->region.getHeight() + 2 * margin);
    cairo_set_line_width(cr, (isFront ? 3 : 1.5) * pixel);
    const double dashes[] = {8 * pixel, 6 * pixel};
    cairo_set_dash(cr, dashes, 2, 0);
    cairo_stroke(cr);

    cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL,
                           isFront ? CAIRO_FONT_WEIGHT_BOLD : CAIRO_FONT_WEIGHT_NORMAL);
    cairo_set_font_size(cr, 18 * pixel);
    cairo_move_to(cr, this->region.minX + (this->number - 1) * 18 * pixel, this->region.minY - 20 * pixel);
    cairo_show_text(cr, std::to_string(this->number).c_str());
}

void MirrorWindow::draw(cairo_t* cr, int width, int height) {
    if (this->frozen) {
        // The window may have been resized since
        double dpiScaling = 1;
        double unused = 1;
        cairo_surface_get_device_scale(this->frozen.get(), &dpiScaling, &unused);
        const double w = cairo_image_surface_get_width(this->frozen.get()) / dpiScaling;
        const double h = cairo_image_surface_get_height(this->frozen.get()) / dpiScaling;
        const double scale = std::min(width / w, height / h);
        cairo_set_source_rgb(cr, 0, 0, 0);
        cairo_paint(cr);
        cairo_translate(cr, (width - w * scale) / 2, (height - h * scale) / 2);
        cairo_scale(cr, scale, scale);
        cairo_set_source_surface(cr, this->frozen.get(), 0, 0);
        cairo_paint(cr);
    } else {
        drawLive(cr, width, height);
    }
}

void MirrorWindow::drawLive(cairo_t* cr, int width, int height) {
    cairo_set_source_rgb(cr, 0, 0, 0);
    cairo_paint(cr);

    if (width <= 0 || height <= 0) {
        return;
    }
    if (this->follow) {
        drawMainView(cr, width, height);
    } else {
        drawArea(cr, width, height);
    }
}

void MirrorWindow::drawMainView(cairo_t* cr, int width, int height) {
    const Range visible(this->view->getLayout()->getVisibleRect());
    if (visible.getWidth() <= 0 || visible.getHeight() <= 0) {
        return;
    }
    const double scale = std::min(width / visible.getWidth(), height / visible.getHeight());
    const double zoom = this->view->getZoom();

    // Layout pixel coordinates, as in the main view
    cairo_translate(cr, (width - visible.getWidth() * scale) / 2, (height - visible.getHeight() * scale) / 2);
    cairo_scale(cr, scale, scale);
    cairo_translate(cr, -visible.minX, -visible.minY);
    cairo_rectangle(cr, visible.minX, visible.minY, visible.getWidth(), visible.getHeight());
    cairo_clip(cr);
    Util::cairo_set_source_rgbi(cr, this->view->getControl()->getSettings()->getBackgroundColor());
    cairo_paint(cr);

    for (auto& pv: this->view->getViewPages()) {
        auto pos = pv->getPixelPosition();
        if (!visible.intersect(Range(pos.x, pos.y, pos.x + pv->getDisplayWidth(), pos.y + pv->getDisplayHeight()))
                     .isValid()) {
            continue;
        }
        xoj::util::CairoSaveGuard guard(cr);
        cairo_translate(cr, pos.x, pos.y);
        cairo_scale(cr, zoom, zoom);
        pv->paintBuffer(cr);
        drawTools(cr, pv.get());
    }
}

void MirrorWindow::drawTools(cairo_t* cr, XojPageView* pv) {
    pv->drawOverlaysForMirror(cr);

    // Selected elements are not part of the page until they are released
    if (auto* selection = this->view->getSelection(); selection && selection->getView() == pv) {
        const double zoom = this->view->getZoom();
        cairo_scale(cr, 1. / zoom, 1. / zoom);
        selection->paint(cr, zoom);
    }
}

void MirrorWindow::drawArea(cairo_t* cr, int width, int height) {
    auto* pv = findView(this->page);
    if (!pv) {
        return;
    }

    const double scale = std::min(width / this->region.getWidth(), height / this->region.getHeight());
    updateBuffer(scale, pv);

    xoj::util::CairoSaveGuard guard(cr);
    // Integer translation: the buffer's pixels match those of the window
    cairo_translate(cr, std::round((width - this->region.getWidth() * scale) / 2 - this->region.minX * scale),
                    std::round((height - this->region.getHeight() * scale) / 2 - this->region.minY * scale));
    cairo_scale(cr, scale, scale);
    cairo_rectangle(cr, this->region.minX, this->region.minY, this->region.getWidth(), this->region.getHeight());
    cairo_clip(cr);

    this->buffer.paintTo(cr);
    drawTools(cr, pv);
}

void MirrorWindow::updateBuffer(double scale, XojPageView* pv) {
    // shortcut: renders on the UI thread, move to a scheduler job if dense pages make the pen lag.
    const int dpiScaling = this->area ? gtk_widget_get_scale_factor(this->area) : 1;
    Document* doc = this->view->getDocument();
    std::shared_lock<Document> lock(*doc);

    if (!this->buffer.isInitialized() || this->buffer.getZoom() != scale || this->bufferDpiScaling != dpiScaling) {
        this->buffer = xoj::view::Mask(dpiScaling, this->region, scale, CAIRO_CONTENT_COLOR_ALPHA);
        this->bufferDpiScaling = dpiScaling;
        this->dirty = this->region;

        this->pdfBackground.reset();
        if (this->page->getBackgroundType().isPdfPage() && this->page->isLayerVisible(0)) {
            if (auto* cache = pv->getXournal()->getCache(); pv->getXournal()->isParked() && cache) {
                // The pdf belongs to a hidden tab
                this->pdfBackground = xoj::view::Mask(dpiScaling, this->region, scale, CAIRO_CONTENT_COLOR_ALPHA);
                cache->render(this->pdfBackground.get(), this->page->getPdfPageNr(), scale, this->page->getWidth(),
                              this->page->getHeight());
            } else if (auto pdfPage = doc->getPdfDocument().getPage(this->page->getPdfPageNr()); pdfPage) {
                this->pdfBackground = xoj::view::Mask(dpiScaling, this->region, scale, CAIRO_CONTENT_COLOR_ALPHA);
                pdfPage->render(this->pdfBackground.get());
            }
        }
    }

    Range rg = this->dirty.intersect(this->region);
    this->dirty = Range();
    if (!rg.isValid()) {
        return;
    }

    // Same padding as in RenderJob, then extend to entire pixels so that clipping does not leave seams
    rg.addPadding(1);
    rg = Range(std::floor(rg.minX * scale) / scale, std::floor(rg.minY * scale) / scale,
               std::ceil(rg.maxX * scale) / scale, std::ceil(rg.maxY * scale) / scale);

    cairo_t* cr = this->buffer.get();
    xoj::util::CairoSaveGuard guard(cr);
    cairo_rectangle(cr, rg.minX, rg.minY, rg.getWidth(), rg.getHeight());
    cairo_clip(cr);
    this->buffer.wipe();

    auto flags = xoj::view::BACKGROUND_SHOW_ALL;
    if (this->pdfBackground.isInitialized()) {
        this->pdfBackground.paintTo(cr);
        flags.showPDF = xoj::view::HIDE_PDF_BACKGROUND;
    }
    DocumentView().drawPage(this->page, cr, false, flags);
}
