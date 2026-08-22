/*
 * Xournal++
 *
 * Toolbar drag & drop helper class
 *
 * @author Xournal++ Team
 * https://github.com/xournalpp/xournalpp
 *
 * @license GNU GPLv2 or later
 */

#pragma once


#include <string>  // for string

#include <gdk/gdk.h>  // for GdkDragContext
#include <glib.h>     // for gint, guint
#include <gtk/gtk.h>  // for GtkWidget, GtkToolbar, GtkToolItem, GtkSelectio...

#include "gui/toolbarMenubar/model/ColorPalette.h"

class AbstractToolItem;
class MainWindow;
class ToolMenuHandler;

class ToolbarAdapter {
public:
    ToolbarAdapter(GtkWidget* toolbar, std::string toolbarName, ToolMenuHandler* toolHandler, MainWindow* window);
    ~ToolbarAdapter();

private:
    void cleanupToolbars();
    void prepareToolItems();
#if GTK_MAJOR_VERSION == 3
    void cleanToolItem(GtkToolItem* it);
    void prepareToolItem(GtkToolItem* it);
#else
    void cleanToolItem(GtkWidget* it);
    void prepareToolItem(GtkWidget* it);
#endif
    void showToolbar();

private:
    /**
     * Remove a toolbar item from the tool where it was
     */
    void removeFromToolbar(AbstractToolItem* item, const std::string& toolbarName, int id);

#if GTK_MAJOR_VERSION == 3
    /**
     * Drag a Toolitem from toolbar
     */
    static void toolitemDragBegin(GtkWidget* widget, GdkDragContext* context, void* unused);

    /**
     * Drag a Toolitem from toolbar STOPPED
     */
    static void toolitemDragEnd(GtkWidget* widget, GdkDragContext* context, void* unused);

    static void toolitemDragDataGet(GtkWidget* widget, GdkDragContext* context, GtkSelectionData* selection_data,
                                    guint info, guint time, ToolbarAdapter* adapter);

    /**
     * A tool item was dragged to the toolbar
     */
    static bool toolbarDragMotionCb(GtkToolbar* toolbar, GdkDragContext* context, gint x, gint y, guint time,
                                    ToolbarAdapter* adapter);
    static void toolbarDragLeafeCb(GtkToolbar* toolbar, GdkDragContext* context, guint time, ToolbarAdapter* adapter);
    static void toolbarDragDataReceivedCb(GtkToolbar* toolbar, GdkDragContext* context, gint x, gint y,
                                          GtkSelectionData* data, guint info, guint time, ToolbarAdapter* adapter);

    /**
     * @brief Wrapper around gtk_toolbar_get_drop index with coorect coordinate handling
     *
     * @param toolbar the corresponding toolbar for the drop index
     * @param x coordinate in toolbar coordinate system
     * @param y coordinate in toolbar coordinate system
     * @param horizontal denotes whether the toolbar is horizontal
     * @return gint position at which drop item should be inserted
     */
    static gint toolbarGetDropIndex(GtkToolbar* toolbar, gint x, gint y, bool horizontal);
#else
    // GtkDragSource "prepare": returns this tool item's drag payload (its ToolItemDragDropData*,
    // via ToolbarDragDropHelper::toolItemGType), read-only.
    static GdkContentProvider* toolitemDragPrepare(GtkDragSource* source, double x, double y, gpointer unused);
    // GtkDragSource "drag-begin": sets ToolItemDragCurrentData for the live preview and the drag
    // icon, then hides the source widget (same visual as GTK3).
    static void toolitemDragBegin(GtkDragSource* source, GdkDrag* drag, gpointer unused);
    // GtkDragSource "drag-end": unlike GTK3 (which removed the item eagerly once the receiving
    // side merely asked for the data), GTK4 tells us here via `deleteData` whether the move
    // actually completed, so the "remove from this toolbar" side effect moves here.
    static void toolitemDragEnd(GtkDragSource* source, GdkDrag* drag, gboolean deleteData, ToolbarAdapter* adapter);

    /**
     * A tool item is being dragged over the toolbar
     */
    static GdkDragAction toolbarDragMotionCb(GtkDropTarget* target, double x, double y, ToolbarAdapter* adapter);
    static void toolbarDragLeaveCb(GtkDropTarget* target, ToolbarAdapter* adapter);
    static gboolean toolbarDragDropCb(GtkDropTarget* target, const GValue* value, double x, double y,
                                      ToolbarAdapter* adapter);

    /**
     * @brief Hand-rolled replacement for gtk_toolbar_get_drop_index(), which has no GtkBox
     * equivalent: walks the box's children and compares (x, y) against each child's bounds.
     *
     * @param toolbar the corresponding toolbar (now a GtkBox) for the drop index
     * @param x coordinate in toolbar coordinate system
     * @param y coordinate in toolbar coordinate system
     * @param horizontal denotes whether the toolbar is horizontal
     * @return gint position at which the drop item should be inserted
     */
    static gint toolbarGetDropIndex(GtkWidget* toolbar, gint x, gint y, bool horizontal);
#endif

private:
    GtkWidget* w;
    std::string toolbarName;
    MainWindow* window;

    Palette palette;
};
