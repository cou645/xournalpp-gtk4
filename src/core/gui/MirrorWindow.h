/*
 * Xournal++
 *
 * A window showing a live copy of an area of a page, e.g. on a projector
 *
 * @author Xournal++ Team
 * https://github.com/xournalpp/xournalpp
 *
 * @license GNU GPLv2 or later
 */

#pragma once

#include <string>  // for string
#include <vector>  // for vector

#include <cairo.h>    // for cairo_t
#include <gtk/gtk.h>  // for GtkWidget

#include "model/PageRef.h"                // for PageRef
#include "util/Color.h"                   // for Color
#include "util/Range.h"                   // for Range
#include "util/raii/CairoWrappers.h"      // for CairoSurfaceSPtr
#include "util/raii/GSourceURef.h"        // for GSourceURef
#include "view/Mask.h"                    // for Mask

class Mirrors;
class XojPageView;
class XournalView;

/**
 * Either shows a picked area, attached to its page: scrolling or zooming the main view does not affect the mirror.
 * Or follows the main view: shows whatever part of the document is visible there.
 * Must only be used from the UI thread.
 */
class MirrorWindow {
public:
    /// @param inPresenter show the mirror on the stage of Kameleon Presenter instead of in a window
    MirrorWindow(XournalView* view, Mirrors* owner, int number, bool inPresenter);
    ~MirrorWindow();

    /// Another tab is shown. A picked area stays visible, even if its page is in a hidden tab.
    void setView(XournalView* view) { this->view = view; }
    MirrorWindow(const MirrorWindow&) = delete;
    MirrorWindow& operator=(const MirrorWindow&) = delete;

    /// @{ The window is opened if need be
    void showArea(const PageRef& page, const Range& region);
    void showSameAs(const MirrorWindow& other);
    /// Follow the main view / go back to the picked area (closes the mirror if there is none)
    void toggleFollow();
    /// @}

    void toggleFreeze();
    void toggleFullscreen();
    void enterFullscreen(GdkMonitor* monitor);
    void leaveFullscreen();

    /// Put the window in front of the others
    void present();

    int getNumber() const;
    Color getColor() const;
    std::string getDescription() const;
    bool isFrozen() const;
    bool isFollowing() const;
    bool isInPresenter() const;
    /// @return the monitor on which the mirror is fullscreen, or nullptr. Only to be compared: it may be unplugged.
    const GdkMonitor* getMonitor() const;

    /// The given area of the page must be rendered anew
    void invalidate(const PageRef& page, const Range& range);
    /// The entire page (including its background) must be rendered anew
    void invalidate(const PageRef& page);

    /// The canvas has been repainted (e.g. the stroke being drawn got longer)
    void queueDraw();

    /// The canvas is being redrawn, maybe because it has been scrolled or zoomed
    void canvasDrawn();

    /// Shows the user which area is mirrored. `cr` is in page coordinates.
    void drawOutline(cairo_t* cr, const PageRef& page, bool isFront) const;

    static std::vector<GdkMonitor*> getMonitors(GdkDisplay* display);
    /// @return may be nullptr
    static const char* getMonitorName(GdkMonitor* monitor);
    /// Make the shortcuts of the main window work in this window too
    static void shareShortcuts(GtkWindow* window, XournalView* view);

private:
    /// Opens the window if need be. The given size is only used for its proportions.
    void open(double width, double height);
    void draw(cairo_t* cr, int width, int height);
    /// @return what the mirror currently shows
    xoj::util::CairoSurfaceSPtr takePicture();
    /// Hand the current picture over to Kameleon Presenter
    void sendToPresenter();
    void drawLive(cairo_t* cr, int width, int height);
    void drawArea(cairo_t* cr, int width, int height);
    void drawMainView(cairo_t* cr, int width, int height);
    /// `cr` is in page coordinates
    void drawTools(cairo_t* cr, XojPageView* pv);
    void updateBuffer(double scale, XojPageView* pv);

    /// @return nullptr if the page is not part of an open document (anymore)
    XojPageView* findView(const PageRef& page) const;

private:
    XournalView* view;
    Mirrors* owner;
    int number;  ///< From 1
    const bool inPresenter;
    xoj::util::GSourceURef sendTimer;

    GtkWidget* window = nullptr;
    GtkWidget* area = nullptr;
    bool fullscreen = false;
    GdkMonitor* monitor = nullptr;  ///< See getMonitor()
    bool follow = false;

    PageRef page;  ///< null if no area has been picked
    Range region;  ///< mirrored area, in page coordinates

    xoj::view::Mask buffer;         ///< The region without tool overlays, at the resolution of the mirror
    xoj::view::Mask pdfBackground;  ///< Rendering a pdf page is slow: keep the result
    int bufferDpiScaling = 0;
    Range dirty;  ///< Part of the buffer which is outdated, in page coordinates

    xoj::util::CairoSurfaceSPtr frozen;  ///< The displayed picture, if the mirror is frozen
};
