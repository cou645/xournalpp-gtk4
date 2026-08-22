#include "PositionInputData.h"

#include "util/gdk4_helper.h"  // for GDK_ALT_MASK

auto PositionInputData::isShiftDown() const -> bool { return state & GDK_SHIFT_MASK; }

auto PositionInputData::isControlDown() const -> bool { return state & GDK_CONTROL_MASK; }

auto PositionInputData::isAltDown() const -> bool { return state & GDK_ALT_MASK; }
