local calc = require("calc")

local GAP = 6  -- between a sum and its answer

function initUi()
  app.registerUi({menu = "Calculate the selected text", callback = "calculate", accelerator = "<Shift><Alt>c"})
end

local function tell(message)
  app.openDialog(message, {"OK"}, "")
end

function calculate()
  local selected = {}
  local ok, texts = pcall(app.getTexts, "selection")  -- raises an error when nothing is selected
  for _, t in ipairs(ok and texts or {}) do selected[t.ref] = true end
  if not next(selected) then
    return tell("Select one or more typed sums first, for example 12*(3+4).\nHandwriting cannot be calculated.")
  end

  app.clearSelection()  -- a selection that was moved only gets its new position now
  local layer, sums, refs = app.getTexts("layer"), {}, {}
  for _, t in ipairs(layer) do
    if selected[t.ref] and not calc.isAnswer(t.text) then
      sums[#sums + 1] = t
      refs[#refs + 1] = t.ref
    end
  end
  table.sort(sums, function(a, b) return a.y < b.y or (a.y == b.y and a.x < b.x) end)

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
  if #refs > 0 then app.addToSelection(refs) end
  app.refreshPage()
  if #problems > 0 then tell("Not calculated:\n" .. table.concat(problems, "\n")) end
end
