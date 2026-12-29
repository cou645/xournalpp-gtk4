local calc = require("calc")
local graph = require("graph")

local GAP = 6  -- between a sum and its answer

function initUi()
  app.registerUi({menu = "Calculate the selected text", callback = "calculate", accelerator = "<Shift><Alt>c"})
  app.registerUi({menu = "Draw a graph of the selected formula (a surface can be turned)", callback = "drawGraph", accelerator = "<Shift><Alt>g"})
end

local function tell(message)
  app.openDialog(message, {"OK"}, "")
end

local function selectAgain(refs)
  if #refs > 0 then app.addToSelection(refs) end  -- an empty selection crashes Xournal++
end

-- Returns the selected texts from top to bottom, their references, and all texts of the layer. Ends the selection.
-- With nothing selected, it is the text box that is being typed in.
local function takeSelectedTexts()
  local selected = {}
  local ok, texts = pcall(app.getTexts, "selection")  -- raises an error when nothing is selected
  for _, t in ipairs(ok and texts or {}) do selected[t.ref] = true end
  if not next(selected) and app.endText() then
    local typed = app.getTexts("layer")
    selected[typed[#typed].ref] = true
  end
  if not next(selected) then return {}, {}, {} end

  app.clearSelection()  -- a selection that was moved only gets its new position now
  local layer, chosen, refs = app.getTexts("layer"), {}, {}
  for _, t in ipairs(layer) do
    if selected[t.ref] and not calc.isAnswer(t.text) then
      chosen[#chosen + 1] = t
      refs[#refs + 1] = t.ref
    end
  end
  table.sort(chosen, function(a, b) return a.y < b.y or (a.y == b.y and a.x < b.x) end)
  return chosen, refs, layer
end

function calculate()
  local sums, refs, layer = takeSelectedTexts()
  if #sums == 0 then
    return tell("Type a sum such as 12*(3+4) with the text tool and press the shortcut again, or select sums you typed before.\nHandwriting cannot be calculated.")
  end

  local answers, old, problems, variables = {}, {}, {}, {}
  for _, t in ipairs(sums) do
    local _, breaks = t.text:gsub("\n", "")
    local height, n = t.height / (breaks + 1), 0
    for line in (t.text .. "\n"):gmatch("(.-)\n") do
      local y = t.y + n * height
      n = n + 1
      local answer, problem = calc.line(line, variables)
      if problem then problems[#problems + 1] = line .. "   (" .. problem .. ")" end
      if answer then
        -- An earlier answer to this line: the sum may have changed, and its width with it
        local keep = false
        for _, o in ipairs(layer) do
          if calc.isAnswer(o.text) and math.abs(o.y - y) < 1 and o.x > t.x and o.x < t.x + t.width + GAP + 60 then
            if o.text == answer and math.abs(o.x - t.x - t.width - GAP) < 1 then
              keep = true
            else
              old[#old + 1] = o.ref
            end
          end
        end
        if not keep then
          answers[#answers + 1] = {text = answer, font = t.font, color = t.color, x = t.x + t.width + GAP, y = y}
        end
      end
    end
  end

  if #old > 0 then
    app.addToSelection(old)
    app.activateAction("delete")
  end
  if #answers > 0 then app.addTexts({texts = answers, allowUndoRedoAction = "grouped"}) end
  selectAgain(refs)
  app.refreshPage()
  if #problems > 0 then tell("Not calculated:\n" .. table.concat(problems, "\n")) end
end

local TURN = 20     -- degrees per press
local drawn = {}    -- the last graph of each formula: its elements, to replace them when it is turned

-- Finds a graph again, wherever it was moved. Returns nil if any part was changed, erased or resized
local function findGraph(g)
  local strokes, texts, dx, dy = {}, {}, nil, nil
  for _, s in ipairs(app.getStrokes("layer")) do strokes[s.ref] = s end
  for _, t in ipairs(app.getTexts("layer")) do texts[t.ref] = t end
  local function same(x, y, old)
    dx, dy = dx or x - old.x, dy or y - old.y
    return math.abs(x - old.x - dx) < 0.01 and math.abs(y - old.y - dy) < 0.01
  end
  for ref, old in pairs(g.strokes) do
    local s = strokes[ref]
    if not s or #s.x ~= old.count or not same(s.x[1], s.y[1], old) or not same(s.x[#s.x], s.y[#s.y], old.last) then return nil end
  end
  for ref, old in pairs(g.texts) do
    local t = texts[ref]
    if not t or t.text ~= old.text or not same(t.x, t.y, old) then return nil end
  end
  return dx, dy
end

-- Finds the formula on the page shown now, which may be another one than when the window was opened
local function findFormula(formula)
  local here, refs, box = {}, {}, {left = math.huge, right = 0, bottom = 0}
  for _, t in ipairs(app.getTexts("layer")) do here[t.ref] = t end
  for i, old in ipairs(formula) do
    local t = here[old.ref]
    if not t or t.text ~= old.text then return {}, {left = 40, right = 40, bottom = 34} end
    refs[i] = t.ref
    box.left, box.right, box.bottom = math.min(box.left, t.x), math.max(box.right, t.x + t.width), math.max(box.bottom, t.y + t.height)
  end
  return refs, box
end

-- Without an angle, a surface which is on the page already is turned a little
local function putOnPage(lines, formula, turn, tilt)
  app.clearSelection()
  local refs, box = findFormula(formula)
  local id = table.concat(lines, "\n")
  local last, dx, dy = drawn[id], nil, nil
  if last then dx, dy = findGraph(last) end
  turn, tilt = turn or (dx and last.turn + TURN or 30), tilt or (dx and last.tilt or 30)
  local ok, g = pcall(graph.build, lines, turn, tilt)
  if not ok then
    selectAgain(refs)
    return tell("No graph:\n" .. g)
  end
  if dx and not g.surface then  -- it is there already
    selectAgain(refs)
    return app.refreshPage()
  end

  local x, y
  if dx then
    x, y = last.x + dx, last.y + dy
    local old = {}
    for ref in pairs(last.strokes) do old[#old + 1] = ref end
    for ref in pairs(last.texts) do old[#old + 1] = ref end
    app.addToSelection(old)
    app.activateAction("delete")
  else
    -- Below the formula, else beside it, else wherever it fits on the page
    local document = app.getDocumentStructure()
    local page = document.pages[document.currentPage]
    x, y = box.left, box.bottom + 6
    if y + g.height > page.pageHeight and box.right + 6 + g.width <= page.pageWidth then
      x, y = box.right + 6, box.bottom - g.height
    end
    x = math.max(0, math.min(x, page.pageWidth - g.width))
    y = math.max(0, math.min(y, page.pageHeight - g.height))
  end

  for _, s in ipairs(g.strokes) do
    for i = 1, #s.x do s.x[i], s.y[i] = s.x[i] + x, s.y[i] + y end
  end
  for _, t in ipairs(g.texts) do t.x, t.y = t.x + x, t.y + y end
  local now = {turn = turn, tilt = tilt, x = x, y = y, strokes = {}, texts = {}}
  for i, ref in ipairs(app.addStrokes({strokes = g.strokes, allowUndoRedoAction = "grouped"})) do
    local s = g.strokes[i]
    now.strokes[ref] = {x = s.x[1], y = s.y[1], count = #s.x, last = {x = s.x[#s.x], y = s.y[#s.y]}}
  end
  for i, ref in ipairs(app.addTexts({texts = g.texts, allowUndoRedoAction = "grouped"})) do now.texts[ref] = g.texts[i] end
  drawn[id] = now
  selectAgain(refs)
  app.refreshPage()
end

function drawGraph()
  local texts, refs = takeSelectedTexts()
  if #texts == 0 then
    return tell("Type a formula with the text tool and press the shortcut again, or select one you typed before. For example\ny = sin(x)/x from -20 to 20\nz = sin(x)*cos(y)")
  end
  local lines = {}
  for _, t in ipairs(texts) do
    for line in (t.text .. "\n"):gmatch("(.-)\n") do lines[#lines + 1] = line end
  end

  local ok, view = pcall(graph.view, lines)
  local found, window = pcall(require, "window")
  if not ok or not view or not found then return putOnPage(lines, texts) end
  selectAgain(refs)
  app.refreshPage()
  local last = drawn[table.concat(lines, "\n")] or {turn = 30, tilt = 30}
  window.show(table.concat(lines, "   "), view, last.turn, last.tilt, function(turn, tilt) putOnPage(lines, texts, turn, tilt) end)
end
