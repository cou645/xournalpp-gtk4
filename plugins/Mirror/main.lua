-- Avoid the letters underlined in the menu bar (F, E, V, N, J, T, P, H): GTK would open the menu every other time
local actions = {
  {menu = "Mirror: choose area (drag a rectangle)", action = "pick", accelerator = "<Shift><Alt>m"},
  {menu = "Mirror: add another (drag, or tap for the same area)", action = "add", accelerator = "<Shift><Alt>a"},
  {menu = "Mirror: next one to the front", action = "next", accelerator = "<Shift><Alt>x"},
  {menu = "Mirror: follow my view / back to area", action = "follow", accelerator = "<Shift><Alt>w"},
  {menu = "Mirror: freeze / go live", action = "freeze", accelerator = "<Shift><Alt>z"},
  {menu = "Mirror: full screen (second display if any) / window", action = "fullscreen", accelerator = "<Shift><Alt>u"},
  {menu = "Mirror: close", action = "close", accelerator = "<Shift><Alt>q"},
  {menu = "Mirror: list of mirrors", action = "list", accelerator = "<Shift><Alt>l"},
  {menu = "Mirror: show in Kameleon Presenter (drag, or tap for the whole page)", action = "presenter", accelerator = "<Shift><Alt>r"},
}

function initUi()
  for i, a in ipairs(actions) do
    app.registerUi({menu = a.menu, callback = "mirror", mode = i, accelerator = a.accelerator})
  end
end

function mirror(i)
  app.mirror(actions[i].action)
end
