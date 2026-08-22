#include "AbstractSidebarPage.h"

#include <gdk/gdk.h>      // for gdk_cursor_new_for_display, gdk_display_get...
#include <glib-object.h>  // for g_object_unref

AbstractSidebarPage::AbstractSidebarPage(Control* control): control(control) {}

AbstractSidebarPage::~AbstractSidebarPage() = default;

void AbstractSidebarPage::selectPageNr(size_t page, size_t pdfPage) {}

auto AbstractSidebarPage::getControl() -> Control* { return this->control; }

void AbstractSidebarPage::setTmpDisabled(bool disabled) {
    GdkCursor* cursor = nullptr;
    if (disabled) {
#if GTK_MAJOR_VERSION == 3
        cursor = gdk_cursor_new_for_display(gdk_display_get_default(), GDK_WATCH);
#else
        cursor = gdk_cursor_new_from_name("wait", nullptr);
#endif
    }

#if GTK_MAJOR_VERSION == 3
    if (gtk_widget_get_window(this->getWidget())) {
        gdk_window_set_cursor(gtk_widget_get_window(this->getWidget()), cursor);
    }
#else
    gtk_widget_set_cursor(this->getWidget(), cursor);
#endif

    gtk_widget_set_sensitive(this->getWidget(), !disabled);


    if (cursor) {
        g_object_unref(cursor);
    }
}
