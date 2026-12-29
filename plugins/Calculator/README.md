# Calculator

`Shift+Alt+C` works out selected sums, `Shift+Alt+G` draws a graph of the selected formula.

A surface (`z = ...`) opens in a window to turn it by dragging. That needs [lgi](https://github.com/lgi-devel/lgi) for
Lua 5.4. LuaGObject can't be used instead: it needs a newer GIRepository library, and Xournal++ crashes when another
plugin has loaded lgi, because both libraries register the same type.

Without it, every press of the shortcut draws the surface turned by another 20 degrees.

Tests: `lua5.4 test.lua` in this folder.
