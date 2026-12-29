/*
 * Xournal++
 *
 * The open mirror windows, and the window listing them
 *
 * @author Xournal++ Team
 * https://github.com/xournalpp/xournalpp
 *
 * @license GNU GPLv2 or later
 */

#pragma once

#include <memory>  // for unique_ptr
#include <vector>  // for vector

#include <cairo.h>    // for cairo_t
#include <gtk/gtk.h>  // for GtkWidget

#include "model/PageRef.h"  // for PageRef
#include "util/Point.h"     // for Point

class ImageSizeSelection;
class MirrorWindow;
class Range;
class XojPageView;
class XournalView;

/**
 * The mirror in front of the others is the one the commands apply to.
 * Must only be used from the UI thread.
 */
class Mirrors {
public:
    Mirrors();
    ~Mirrors();
    Mirrors(const Mirrors&) = delete;
    Mirrors& operator=(const Mirrors&) = delete;

    /// The view of the tab which is shown
    void setView(XournalView* view);

    enum Command {
        PICK,        ///< The next drag selects the area of the front mirror (opened if need be). A simple tap cancels.
        ADD,         ///< The next drag selects the area of a new mirror. A simple tap duplicates the front mirror.
        NEXT,        ///< Bring another mirror to the front
        FOLLOW,      ///< Follow the main view / go back to the selected area
        FREEZE,      ///< Keep showing the current picture / go live
        FULLSCREEN,  ///< Toggle fullscreen, on another monitor than the main window's if there is one
        CLOSE,
        LIST,      ///< Show the list of mirrors
        PRESENTER  ///< The next drag selects the area to show in Kameleon Presenter. A simple tap selects the page.
    };
    void execute(Command command);

    bool isPicking() const;
    /**
     * Input for picking, in layout pixel coordinates.
     * @param source identifies the input handler: once started, only the same source can proceed
     * @return whether the input was used
     */
    void pickStart(const void* source, xoj::util::Point<double> pos);
    bool pickMotion(const void* source, xoj::util::Point<double> pos);
    bool pickEnd(const void* source);

    /// Something changed on the page, see MirrorWindow
    void invalidate(const PageRef& page, const Range& range);
    void invalidate(const PageRef& page);
    void queueDraw();
    void canvasDrawn();

    /// Shows the user which areas are mirrored. `cr` is in page coordinates.
    void drawOutlines(cairo_t* cr, const PageRef& page) const;

    /// Update the list and the outlines
    void changed();

    /// For the mirror windows
    void close(MirrorWindow* mirror);
    void activated(MirrorWindow* mirror);  ///< The window got the focus, so it is in front
    /// @return the best monitor for this mirror: preferably neither the main window's nor one used by another mirror
    GdkMonitor* chooseMonitor(const MirrorWindow* mirror) const;

private:
    MirrorWindow* front() const;
    MirrorWindow* find(int number) const;
    /// @return nullptr if there are too many mirrors already
    MirrorWindow* add(bool inPresenter = false);
    void toFront(MirrorWindow* mirror);
    void moveLayer(MirrorWindow* mirror, bool up);

    void showList();
    void fillList();

private:
    XournalView* view = nullptr;
    std::vector<std::unique_ptr<MirrorWindow>> mirrors;  ///< From back to front

    GtkWidget* list = nullptr;
    guint listUpdate = 0;

    // Picking
    bool picking = false;
    bool pickForNewMirror = false;
    bool pickForPresenter = false;
    const void* pickSource = nullptr;
    PageRef pickPage;
    std::unique_ptr<ImageSizeSelection> pickSelection;
};
