/*
 * Xournal++
 *
 * header for missing gdk4 functions (part of the gtk4 port)
 * will be removed later
 *
 * @author Xournal++ Team
 * https://github.com/xournalpp/xournalpp
 *
 * @license GNU GPLv2 or later
 */

#pragma once

#include <gdk/gdk.h>

#if GDK_MAJOR_VERSION == 3
// Real GTK4 declares all of these natively; this header only exists to let GTK3 builds call
// them under their eventual GTK4 names.

/*** GdkEvent ***/
GdkModifierType gdk_event_get_modifier_state(GdkEvent* event);

/*** GdkKeyEvent ***/
GdkModifierType gdk_key_event_get_consumed_modifiers(GdkEvent* event);
guint gdk_key_event_get_keyval(GdkEvent* event);

// GTK4 renames the "fourth modifier key" (usually Alt) from GDK_MOD1_MASK to GDK_ALT_MASK;
// same bit value, so a plain alias is exact under GTK3.
#define GDK_ALT_MASK GDK_MOD1_MASK

#endif  // GDK_MAJOR_VERSION == 3
