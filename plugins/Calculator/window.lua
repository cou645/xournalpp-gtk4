-- The window in which a surface is turned by dragging

-- LuaGObject if possible, else lgi. Never both: Xournal++ crashes when two plugins load different ones, so an lgi
-- which is in memory already wins. The plugins Calculator and XournalppMcp choose the same way.
local function loaded(name)
  local f = io.open("/proc/self/maps")
  local maps = f and f:read("a") or ""
  if f then f:close() end
  return maps:find(name, 1, true) ~= nil
end

local function gobject()
  if not loaded("libgirepository-1.0") then
    local ok, lib = pcall(require, "LuaGObject")
    if ok then return lib end
    if loaded("libgirepository-2.0") then error(lib) end
  end
  return require("lgi")
end

local lib = gobject()
local Gtk, Gdk, Gio = lib.require("Gtk", "4.0"), lib.require("Gdk", "4.0"), lib.require("Gio", "2.0")

local open  -- the window which is shown now
local window = {}

local function setColour(cr, c)
  cr:set_source_rgb((c >> 16 & 255) / 255, (c >> 8 & 255) / 255, (c & 255) / 255)
end

local function trace(cr, s)
  cr:move_to(s.x[1], s.y[1])
  for i = 2, #s.x do cr:line_to(s.x[i], s.y[i]) end
end

local function paint(cr, width, height, d)
  cr:set_source_rgb(1, 1, 1)
  cr:paint()
  local scale = math.min(width / d.width, height / d.height)
  cr:translate((width - d.width * scale) / 2, (height - d.height * scale) / 2)
  cr:scale(scale, scale)
  for _, s in ipairs(d.strokes) do
    setColour(cr, s.color)
    cr:set_line_width(s.width)
    trace(cr, s)
    cr:stroke()
  end
  cr:set_line_width(0.5)
  for _, face in ipairs(d.faces) do
    trace(cr, face)
    cr:close_path()
    cr:set_source_rgb(1, 1, 1)
    cr:fill_preserve()
    setColour(cr, face.color)
    cr:stroke()
  end
  for _, t in ipairs(d.texts) do
    setColour(cr, t.color)
    cr:set_font_size(t.font.size)
    cr:move_to(t.x, t.y + t.font.size)
    cr:show_text(t.text)
  end
end

-- view: from graph.view. put(turn, tilt) is called for the button
function window.show(title, view, turn, tilt, put)
  if open then open:close() end
  local area = Gtk.DrawingArea {content_width = 560, content_height = 560, hexpand = true, vexpand = true}
  area:set_draw_func(function(_, cr, width, height) paint(cr, width, height, view(turn, tilt)) end)
  local function turnTo(newTurn, newTilt)
    turn, tilt = newTurn % 360, math.max(5, math.min(90, newTilt))
    area:queue_draw()
  end

  local drag, startTurn, startTilt = Gtk.GestureDrag(), nil, nil
  drag.on_drag_begin = function() startTurn, startTilt = turn, tilt end
  drag.on_drag_update = function(_, dx, dy) turnTo(startTurn + dx / 2, startTilt + dy / 2) end
  area:add_controller(drag)

  local button = Gtk.Button {label = "Put on page"}
  button:add_css_class("suggested-action")
  local bar = Gtk.Box {orientation = "HORIZONTAL", spacing = 12, margin_top = 8, margin_bottom = 8, margin_start = 12, margin_end = 12}
  bar:append(Gtk.Label {label = "Drag to turn, or use the arrow keys", hexpand = true, xalign = 0})
  bar:append(button)
  local box = Gtk.Box {orientation = "VERTICAL"}
  box:append(area)
  box:append(bar)

  local application = Gio.Application.get_default()
  local win = Gtk.Window {title = title, child = box, transient_for = application and application:get_active_window()}
  win:set_default_widget(button)
  button.on_clicked = function()
    win:close()
    put(turn, tilt)
  end
  win.on_close_request = function()
    if open == win then open = nil end
    return false
  end

  local steps = {[Gdk.KEY_Left] = {-5, 0}, [Gdk.KEY_Right] = {5, 0}, [Gdk.KEY_Up] = {0, -5}, [Gdk.KEY_Down] = {0, 5}}
  local keys = Gtk.EventControllerKey {propagation_phase = "CAPTURE"}
  keys.on_key_pressed = function(_, key)
    if key == Gdk.KEY_Escape then win:close() return true end
    if not steps[key] then return false end
    turnTo(turn + steps[key][1], tilt + steps[key][2])
    return true
  end
  win:add_controller(keys)

  open = win
  win:present()
  button:grab_focus()
end

return window
