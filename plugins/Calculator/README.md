# Calculator

`Shift+Alt+C` works out selected sums, `Shift+Alt+G` draws a graph of the selected formula.

A surface (`z = ...`) opens in a window to turn it by dragging. That needs
[LuaGObject](https://github.com/vtrlx/LuaGObject) 0.10.5 (MIT licence) for Lua 5.4 in this folder, which is not part
of the repository:

    make LUA_VERSION=5.4 LUA_CFLAGS=-I/usr/include/lua5.4 PREFIX=.../plugins/Calculator/LuaGObject-0.10.5 install

Without it, every press of the shortcut draws the surface turned by another 20 degrees.

Tests: `lua5.4 test.lua` in this folder.
