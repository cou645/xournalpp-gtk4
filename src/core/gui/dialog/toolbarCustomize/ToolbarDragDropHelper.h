/*
 * Xournal++
 *
 * Toolbar drag and drop helpers
 *
 * @author Xournal++ Team
 * https://github.com/xournalpp/xournalpp
 *
 * @license GNU GPLv2 or later
 */

#pragma once

#include <gdk/gdk.h>  // for GdkAtom, GdkDragContext, _GdkAtom
#include <gtk/gtk.h>  // for GtkWidget, GtkTargetEntry

namespace ToolbarDragDropHelper {
#if GTK_MAJOR_VERSION == 3
void dragDestAddToolbar(GtkWidget* target);
void dragSourceAddToolbar(GtkWidget* widget);

auto gdk_context_set_icon_from_image(GdkDragContext* ctx, GtkWidget* image) -> bool;

extern const GdkAtom atomToolItem;
extern const GtkTargetEntry dropTargetEntry;
#else
// GTK4 replaces GTK3's shared, mutable per-widget target list (GtkTargetList/GdkAtom) with one
// GtkDragSource/GtkDropTarget controller object per widget, each declaring its own accepted
// GdkContentFormats up front. This drag-and-drop has always been same-app-only
// (GTK_TARGET_SAME_APP under GTK3), so the payload is a raw in-process pointer carried via
// G_TYPE_POINTER rather than anything that needs real (de)serialization.
constexpr GType toolItemGType = G_TYPE_POINTER;

// Creates and attaches a GtkDropTarget (accepting toolItemGType, GDK_ACTION_MOVE) to `widget`,
// returning it so the caller connects its own "motion"/"leave"/"drop" handlers - mirroring how
// dragDestAddToolbar() only registered the accepted format under GTK3, leaving signal wiring to
// the caller.
auto addDropTarget(GtkWidget* widget) -> GtkDropTarget*;

// Creates and attaches a GtkDragSource (GDK_ACTION_MOVE) to `widget`, returning it so the caller
// connects its own "prepare"/"drag-begin"/"drag-end" handlers.
auto addDragSource(GtkWidget* widget) -> GtkDragSource*;

// Replaces gdk_context_set_icon_from_image()'s whole GtkImage-storage-type switch: GTK4 takes a
// single GdkPaintable* as the drag icon regardless of the underlying image source.
void setDragIconFromWidget(GtkDragSource* source, GtkWidget* iconWidget);
void setDragIconFromPixbuf(GtkDragSource* source, GdkPixbuf* pixbuf);
#endif
};  // namespace ToolbarDragDropHelper
