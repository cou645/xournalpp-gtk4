#include "StylePopoverFactory.h"

#include <utility>  // for move

#include <glib.h>
#include <gtk/gtk.h>

#include "util/GtkUtil.h"
#include "util/gtk4_helper.h"


StylePopoverFactory::StylePopoverFactory(Action styleAction, std::vector<Entry> entries):
        entries(std::move(entries)), styleAction(styleAction) {}

GtkWidget* StylePopoverFactory::createPopover() const {
    GtkWidget* popover = gtk_popover_new();
    GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_popover_set_child(GTK_POPOVER(popover), box);

    // Patch #11: stash `this` on the popover itself, so the "clicked" handler below (a plain function
    // pointer, no captures) can reach onForceClick without needing its own heap-allocated context.
    g_object_set_data(G_OBJECT(popover), "xoj-style-popover-factory", const_cast<StylePopoverFactory*>(this));

    const char* actionName = Action_toString(styleAction);
#if GTK_MAJOR_VERSION == 3
    GtkRadioButton* group = nullptr;
#else
    GtkCheckButton* group = nullptr;
#endif
    auto appendItem = [&](const StylePopoverFactory::Entry& e) {
#if GTK_MAJOR_VERSION == 3
        GtkWidget* btn = gtk_radio_button_new_from_widget(group);
        group = GTK_RADIO_BUTTON(btn);
        xoj::util::gtk::setRadioButtonActionName(GTK_RADIO_BUTTON(btn), "win", actionName);
        g_signal_connect_object(btn, "clicked", G_CALLBACK(+[](GtkButton* btn, gpointer popover) {
                                    gtk_popover_popdown(GTK_POPOVER(popover));
                                    // Patch #11: GTK's own change-state signal (which normally drives
                                    // the action's callback, see ActionDatabase.cpp) never fires when
                                    // the clicked entry is already the active one - nothing else would
                                    // otherwise happen in that case. onForceClick, if set, makes sure
                                    // the underlying state gets applied regardless.
                                    auto* factory = static_cast<const StylePopoverFactory*>(g_object_get_data(
                                            G_OBJECT(popover), "xoj-style-popover-factory"));
                                    if (factory != nullptr && factory->onForceClick) {
                                        factory->onForceClick(
                                                gtk_actionable_get_action_target_value(GTK_ACTIONABLE(btn)));
                                    }
                                }),
                                popover, GConnectFlags(0));
#else
        // GTK4 drops GtkRadioButton entirely; GtkCheckButton grows the same mutual-exclusivity
        // behavior via gtk_check_button_set_group().
        GtkWidget* btn = gtk_check_button_new();
        gtk_check_button_set_group(GTK_CHECK_BUTTON(btn), group);
        group = GTK_CHECK_BUTTON(btn);
        gtk_actionable_set_action_name(GTK_ACTIONABLE(btn), (std::string("win.") + actionName).c_str());
        g_signal_connect_object(
                btn, "toggled", G_CALLBACK(+[](GtkCheckButton* btn, gpointer popover) {
                    if (!gtk_check_button_get_active(btn)) {
                        return;
                    }
                    gtk_popover_popdown(GTK_POPOVER(popover));
                    // Patch #11: see the GTK3 branch above for why onForceClick exists.
                    auto* factory = static_cast<const StylePopoverFactory*>(
                            g_object_get_data(G_OBJECT(popover), "xoj-style-popover-factory"));
                    if (factory != nullptr && factory->onForceClick) {
                        factory->onForceClick(gtk_actionable_get_action_target_value(GTK_ACTIONABLE(btn)));
                    }
                }),
                popover, GConnectFlags(0));
#endif
        gtk_actionable_set_action_target_value(GTK_ACTIONABLE(btn), e.target.get());
        if (!e.icon.empty()) {
            GtkWidget* hbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 5);
#if GTK_MAJOR_VERSION == 3
            gtk_box_append(GTK_BOX(hbox), gtk_image_new_from_icon_name(e.icon.c_str(), GTK_ICON_SIZE_LARGE_TOOLBAR));
#else
            // GTK4 drops the icon-size argument; 24px matches the old GTK_ICON_SIZE_LARGE_TOOLBAR.
            GtkWidget* img = gtk_image_new_from_icon_name(e.icon.c_str());
            gtk_image_set_pixel_size(GTK_IMAGE(img), 24);
            gtk_box_append(GTK_BOX(hbox), img);
#endif
            gtk_box_append(GTK_BOX(hbox), gtk_label_new(e.name.c_str()));
#if GTK_MAJOR_VERSION == 3
            gtk_button_set_child(GTK_BUTTON(btn), hbox);
#else
            // btn is a GtkCheckButton under GTK4, not a GtkButton subclass - use its own setters.
            gtk_check_button_set_child(GTK_CHECK_BUTTON(btn), hbox);
#endif
        } else {
#if GTK_MAJOR_VERSION == 3
            gtk_button_set_label(GTK_BUTTON(btn), e.name.c_str());
#else
            gtk_check_button_set_label(GTK_CHECK_BUTTON(btn), e.name.c_str());
#endif
        }
        gtk_box_append(GTK_BOX(box), btn);
    };

    for (const auto& e: entries) {
        appendItem(e);
    }

#if GTK_MAJOR_VERSION == 3
    gtk_widget_show_all(box);
#endif
    return popover;
}
