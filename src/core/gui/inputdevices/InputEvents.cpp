//
// Created by ulrich on 17.05.19.
//

#include "InputEvents.h"

#include "control/settings/Settings.h"       // for Settings
#include "control/settings/SettingsEnums.h"  // for InputDeviceTypeOption
#include "util/Point.h"
#include "util/gdk4_helper.h"

static auto translateEventType(GdkEventType type) -> InputEventType {
    switch (type) {
        case GDK_MOTION_NOTIFY:
        case GDK_TOUCH_UPDATE:
            return MOTION_EVENT;
        case GDK_BUTTON_PRESS:
        case GDK_TOUCH_BEGIN:
            return BUTTON_PRESS_EVENT;
#if GDK_MAJOR_VERSION == 3
        case GDK_2BUTTON_PRESS:
            return BUTTON_2_PRESS_EVENT;
        case GDK_3BUTTON_PRESS:
            return BUTTON_3_PRESS_EVENT;
#endif
        // Todo(gtk4): GTK4 drops GDK_2BUTTON_PRESS/GDK_3BUTTON_PRESS as event types entirely -
        // click-count now comes from GtkGestureClick's n_press on its "pressed" signal instead of
        // being a distinct GdkEvent type. Nothing maps to BUTTON_2/3_PRESS_EVENT here anymore.
        case GDK_BUTTON_RELEASE:
        case GDK_TOUCH_END:
        case GDK_TOUCH_CANCEL:
            return BUTTON_RELEASE_EVENT;
        case GDK_ENTER_NOTIFY:
            return ENTER_EVENT;
        case GDK_LEAVE_NOTIFY:
            return LEAVE_EVENT;
        case GDK_PROXIMITY_IN:
            return PROXIMITY_IN_EVENT;
        case GDK_PROXIMITY_OUT:
            return PROXIMITY_OUT_EVENT;
        case GDK_SCROLL:
            return SCROLL_EVENT;
        case GDK_GRAB_BROKEN:
            return GRAB_BROKEN_EVENT;
        default:
            // Events we do not care about or handle otherwise (e.g. key events)
            return UNKNOWN;
    }
}

auto InputEvents::translateDeviceType(const std::string& name, GdkInputSource source, Settings* settings)
        -> InputDeviceClass {
    InputDeviceTypeOption deviceType = settings->getDeviceClassForDevice(name, source);
    switch (deviceType) {
        case InputDeviceTypeOption::Disabled:
            return INPUT_DEVICE_IGNORE;
        case InputDeviceTypeOption::Mouse:
        case InputDeviceTypeOption::MouseKeyboardCombo:
            return INPUT_DEVICE_MOUSE;
        case InputDeviceTypeOption::Pen:
            return INPUT_DEVICE_PEN;
        case InputDeviceTypeOption::Eraser:
            return INPUT_DEVICE_ERASER;
        case InputDeviceTypeOption::Touchscreen:
            return INPUT_DEVICE_TOUCHSCREEN;
        default:
            return INPUT_DEVICE_IGNORE;
    }
}

auto InputEvents::translateDeviceType(GdkDevice* device, Settings* settings) -> InputDeviceClass {
    return translateDeviceType(gdk_device_get_name(device), gdk_device_get_source(device), settings);
}

auto InputEvents::translateEvent(GdkEvent* sourceEvent, Settings* settings,
                                 const xoj::util::Point<double>& relativeOffset, GtkWidget* widget) -> InputEvent {
    InputEvent targetEvent{};

    // Map the event type to our internal ones
    GdkEventType sourceEventType = gdk_event_get_event_type(sourceEvent);
    targetEvent.type = translateEventType(sourceEventType);

#if GDK_MAJOR_VERSION == 3
    targetEvent.device = gdk_event_get_source_device(sourceEvent);
#else
    // GTK4 drops the virtual/physical device split entirely (gdk_event_get_source_device() is
    // gone) - gdk_event_get_device() already returns a physical device.
    targetEvent.device = gdk_event_get_device(sourceEvent);
#endif
    targetEvent.deviceClass = translateDeviceType(targetEvent.device, settings);

    targetEvent.deviceName = gdk_device_get_name(targetEvent.device);
    targetEvent.deviceId = DeviceId(targetEvent.device);

    // Copy both coordinates of the event
#if GDK_MAJOR_VERSION == 3
    gdk_event_get_coords(sourceEvent, &targetEvent.absolute.x, &targetEvent.absolute.y);
#else
    // gdk_event_get_position() returns *surface*-relative coordinates ("this position is in
    // surface coordinates" - GDK4 docs), not coordinates relative to `widget`, unlike GTK3's
    // gdk_event_get_coords(). GtkEventControllerLegacy hands back the raw GdkEvent with no
    // widget-relative translation applied (that's specifically why it exists, for code needing
    // unmediated event access) - so unlike convenience controllers (e.g. GtkGestureClick), we must
    // reproject the surface-relative point into `widget`'s own coordinate space ourselves, the
    // same way Control.cpp's getPageViewAndPosUnderCursor() does for gdk_surface_get_device_position().
    double surfaceX = 0.0;
    double surfaceY = 0.0;
    gdk_event_get_position(sourceEvent, &surfaceX, &surfaceY);
    graphene_point_t surfacePoint{static_cast<float>(surfaceX), static_cast<float>(surfaceY)};
    graphene_point_t widgetPoint;
    [[maybe_unused]] gboolean computeOk =
            gtk_widget_compute_point(GTK_WIDGET(gtk_widget_get_root(widget)), widget, &surfacePoint, &widgetPoint);
    targetEvent.absolute.x = widgetPoint.x;
    targetEvent.absolute.y = widgetPoint.y;
#endif
    targetEvent.relative = targetEvent.absolute + relativeOffset;

    // Copy the event button if there is any
    if (targetEvent.type == BUTTON_PRESS_EVENT || targetEvent.type == BUTTON_RELEASE_EVENT) {
#if GDK_MAJOR_VERSION == 3
        gdk_event_get_button(sourceEvent, &targetEvent.button);
#else
        // gdk_button_event_get_button() is a typed accessor - only valid for genuine button
        // events; touch events also map to BUTTON_PRESS_EVENT/BUTTON_RELEASE_EVENT above but get
        // their button number hardcoded to 1 below instead.
        if (sourceEventType == GDK_BUTTON_PRESS || sourceEventType == GDK_BUTTON_RELEASE) {
            targetEvent.button = gdk_button_event_get_button(sourceEvent);
        }
#endif
    }
    if (sourceEventType == GDK_TOUCH_BEGIN || sourceEventType == GDK_TOUCH_END || sourceEventType == GDK_TOUCH_CANCEL) {
        // As we only handle single finger events we can set the button statically to 1
        targetEvent.button = 1;
    }
    targetEvent.state = gdk_event_get_modifier_state(sourceEvent);

    // Copy the timestamp
    targetEvent.timestamp = gdk_event_get_time(sourceEvent);

    // Copy the pressure data
    gdk_event_get_axis(sourceEvent, GDK_AXIS_PRESSURE, &targetEvent.pressure);

    // Copy the event sequence if there is any, and report no pressure
    if (sourceEventType == GDK_TOUCH_BEGIN || sourceEventType == GDK_TOUCH_UPDATE || sourceEventType == GDK_TOUCH_END ||
        sourceEventType == GDK_TOUCH_CANCEL) {
        targetEvent.sequence = gdk_event_get_event_sequence(sourceEvent);
        targetEvent.pressure = Point::NO_PRESSURE;
    }

    return targetEvent;
}
