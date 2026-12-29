# Calculator

`Shift+Alt+C` works out selected sums, `Shift+Alt+G` draws a graph of the selected formula.

A surface (`z = ...`) opens in a window to turn it by dragging. That needs
[LuaGObject](https://github.com/vtrlx/LuaGObject), or else [lgi](https://github.com/lgi-devel/lgi), for Lua 5.4:

    make LUA_VERSION=5.4 LUA_CFLAGS=-I/usr/include/lua5.4 PREFIX=/usr/local install

Only one of the two can be loaded in Xournal++, or it crashes. If another plugin has loaded lgi, the window uses lgi too.
A plugin of your own should choose the same way: see `gobject()` in `window.lua`.

Without either, every press of the shortcut draws the surface turned by another 20 degrees.

Tests: `lua5.4 test.lua` in this folder.
