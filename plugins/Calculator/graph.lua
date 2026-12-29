-- Turns typed formulas into pen strokes: curves for y = ..., surfaces with hidden lines removed for z = ...
-- Knows nothing about Xournal++. All results are in points, from the top left corner of the graph.
local calc = require("calc")
local graph = {}

local COLOURS = {0x1f5fbf, 0xc0392b, 0x1e8449, 0x8e44ad, 0xd68910}
local GREY = 0x555555
local WIDTH, HEIGHT, MARGIN = 260, 180, 24
local FONT = 7

-- Range that shows the interesting part: poles such as 1/x at 0 would flatten everything else
local function range(values)
  if #values == 0 then error("nothing to draw in this range", 0) end
  table.sort(values)
  local lo, hi = values[1], values[#values]
  local low, high = values[1 + #values * 5 // 100], values[#values - #values * 5 // 100]
  if hi - lo > 6 * (high - low) and high > low then
    local pad = (high - low) / 4
    lo, hi = math.max(lo, low - pad), math.min(hi, high + pad)
  end
  if hi - lo <= 1e-12 * math.max(1, math.abs(hi)) then
    local pad = math.max(1, math.abs(hi) / 2)
    lo, hi = lo - pad, hi + pad
  end
  return lo, hi
end

-- Narrows the gap between two places until it is as good as nothing, keeping "same" true for the first
local function narrow(a, b, same)
  for _ = 1, 45 do
    local m = a + (b - a) * 0.4871  -- not the middle, which is often exactly the pole
    if same(m) then a = m else b = m end
  end
  return a, b
end

-- Samples f and returns lists of {position, value} without gaps or jumps in between
local function sample(f, from, to, count, jump)
  local parts, part = {}, {}
  local function add(t, v) part[#part + 1] = {t, v} end
  local function cut()
    if #part > 1 then parts[#parts + 1] = part end
    part = {}
  end
  local t0, v0
  for i = 0, count do
    local t = from + (to - from) * i / count
    local v = f(t)
    if i > 0 and (v == nil) ~= (v0 == nil) then  -- where the function starts or ends
      if v0 then
        local a = narrow(t0, t, function(m) return f(m) ~= nil end)
        add(a, f(a))
        cut()
      else
        local a = narrow(t, t0, function(m) return f(m) ~= nil end)
        add(a, f(a))
      end
    elseif v and v0 and math.abs(v - v0) > jump then
      local a, b, va, vb = t0, t, v0, v
      for _ = 1, 45 do
        local m = a + (b - a) * 0.4871
        local vm = f(m)
        if not vm then break end
        if math.abs(vm - va) > math.abs(vb - vm) then b, vb = m, vm else a, va = m, vm end
      end
      if math.abs(vb - va) > jump / 2 then
        add(a, va)
        cut()
        add(b, vb)
      end
    end
    if v then add(t, v) end
    t0, v0 = t, v
  end
  cut()
  return parts
end

local function newDrawing(width, height)
  return {strokes = {}, width = width, height = height}
end

local function addStroke(d, x, y, colour, width)
  if #x > 1 then
    d.strokes[#d.strokes + 1] = {x = x, y = y, color = colour, width = width, tool = "pen", fill = -1, lineStyle = "plain"}
  end
end

-- What labels are made of: lines of x, y pairs, 4 wide and 6 high. As pen strokes, the eraser removes labels too
local GLYPHS = {
  ["0"] = {{1,0, 3,0, 4,1, 4,5, 3,6, 1,6, 0,5, 0,1, 1,0}},
  ["1"] = {{0.5,1.5, 2,0, 2,6}},
  ["2"] = {{0,1, 1,0, 3,0, 4,1, 4,2, 0,6, 4,6}},
  ["3"] = {{0,0, 4,0, 2,2.5, 3,2.5, 4,3.5, 4,5, 3,6, 1,6, 0,5}},
  ["4"] = {{3,6, 3,0, 0,4, 4,4}},
  ["5"] = {{4,0, 0,0, 0,2.5, 3,2.5, 4,3.5, 4,5, 3,6, 0,6}},
  ["6"] = {{3,0, 1,1.5, 0,3.5, 0,5, 1,6, 3,6, 4,5, 4,4, 3,3, 1,3, 0,4}},
  ["7"] = {{0,0, 4,0, 1.5,6}},
  ["8"] = {{1,3, 0,2, 0,1, 1,0, 3,0, 4,1, 4,2, 3,3, 1,3, 0,4, 0,5, 1,6, 3,6, 4,5, 4,4, 3,3}},
  ["9"] = {{1,6, 3,4.5, 4,2.5, 4,1, 3,0, 1,0, 0,1, 0,2, 1,3, 3,3, 4,2}},
  ["-"] = {{0.5,3.3, 3.5,3.3}},
  ["."] = {{1.8,5.7, 2.2,6}},
  ["×"] = {{0.5,2, 3.5,5}, {3.5,2, 0.5,5}},
  ["^"] = {{0.5,2, 2,0, 3.5,2}},
  x = {{0,2, 4,6}, {4,2, 0,6}},
  y = {{0,2, 2,5}, {4,2, 1,8}},
  z = {{0,2, 4,2, 0,6, 4,6}},
}

local function addText(d, s, x, y, align)
  local step, size = FONT * 0.55, FONT * 0.12
  x = math.max(0, math.min(x - utf8.len(s) * step * align, d.width - utf8.len(s) * step))
  y = math.max(0, y + FONT * 0.34)
  for _, code in utf8.codes(s) do
    for _, line in ipairs(GLYPHS[utf8.char(code)]) do
      local px, py = {}, {}
      for i = 1, #line, 2 do px[#px + 1], py[#py + 1] = x + line[i] * size * 0.8, y + line[i + 1] * size end
      addStroke(d, px, py, GREY, 0.5)
    end
    x = x + step
  end
end

-- Adds the pieces of a curve that lie between top and bottom
local function addClipped(d, points, top, bottom, colour)
  local x, y = {}, {}
  local function flush()
    addStroke(d, x, y, colour, 1.2)
    x, y = {}, {}
  end
  for i = 2, #points do
    local ax, ay, bx, by = points[i - 1][1], points[i - 1][2], points[i][1], points[i][2]
    local from, to = 0, 1
    if ay ~= by then
      local t1, t2 = (top - ay) / (by - ay), (bottom - ay) / (by - ay)
      from, to = math.max(0, math.min(t1, t2)), math.min(1, math.max(t1, t2))
    elseif ay < top or ay > bottom then
      from, to = 1, 0
    end
    if from < to then
      if #x == 0 then x[1], y[1] = ax + (bx - ax) * from, ay + (by - ay) * from end
      x[#x + 1], y[#y + 1] = ax + (bx - ax) * to, ay + (by - ay) * to
    end
    if to < 1 or from >= to then flush() end
  end
  flush()
end

local function niceStep(span)
  local power = 10 ^ math.floor(math.log(span / 5, 10))
  local n = span / 5 / power
  return power * (n < 1.5 and 1 or n < 3.5 and 2 or n < 7.5 and 5 or 10)
end

local function label(v, step)
  return (calc.format(math.floor(v / step + 0.5) * step))
end

local function curves(formulas, from, to)
  local d = newDrawing(WIDTH + 2 * MARGIN, HEIGHT + 2 * MARGIN)
  local values = {}
  for _, f in ipairs(formulas) do
    for i = 0, 400 do values[#values + 1] = f.value(from + (to - from) * (i + 0.5) / 401) end
  end
  local lo, hi = range(values)
  local function px(x) return MARGIN + (x - from) / (to - from) * WIDTH end
  local function py(y) return MARGIN + (hi - y) / (hi - lo) * HEIGHT end

  local axisX = px(math.max(from, math.min(to, 0)))
  local axisY = py(math.max(lo, math.min(hi, 0)))
  addStroke(d, {MARGIN, MARGIN + WIDTH}, {axisY, axisY}, GREY, 0.7)
  addStroke(d, {axisX, axisX}, {MARGIN, MARGIN + HEIGHT}, GREY, 0.7)
  local step = niceStep(to - from)
  for i = math.ceil(from / step - 1e-9), math.floor(to / step + 1e-9) do
    local x = px(i * step)
    addStroke(d, {x, x}, {axisY - 2, axisY + 2}, GREY, 0.7)
    if math.abs(x - axisX) > 1 then addText(d, label(i * step, step), x, axisY + 2, 0.5) end
  end
  step = niceStep(hi - lo)
  for i = math.ceil(lo / step - 1e-9), math.floor(hi / step + 1e-9) do
    local y = py(i * step)
    addStroke(d, {axisX - 2, axisX + 2}, {y, y}, GREY, 0.7)
    if math.abs(y - axisY) > 1 then addText(d, label(i * step, step), axisX - 4, y - FONT * 0.7, 1) end
  end
  addText(d, "x", MARGIN + WIDTH + 4, axisY - FONT * 0.7, 0)
  addText(d, "y", axisX, MARGIN - FONT * 1.7, 0.5)

  for i, f in ipairs(formulas) do
    for _, part in ipairs(sample(f.value, from, to, 500, (hi - lo) / 5)) do
      for _, p in ipairs(part) do p[1], p[2] = px(p[1]), py(p[2]) end
      addClipped(d, part, MARGIN, MARGIN + HEIGHT, COLOURS[(i - 1) % #COLOURS + 1])
    end
  end
  return d
end

local CELLS, EVERY = 60, 3  -- surface detail, and which grid lines are drawn
local PIXELS = 2            -- hidden line check: pixels per point

-- Returns the values of each formula on the grid, and the range to show
local function sampleGrids(formulas, from, to)
  local values, grids = {}, {}
  for g, f in ipairs(formulas) do
    grids[g] = {}
    for i = 0, CELLS do
      for j = 0, CELLS do
        local v = f.value(from + (to - from) * i / CELLS, from + (to - from) * j / CELLS)
        grids[g][i * (CELLS + 1) + j] = v
        values[#values + 1] = v
      end
    end
  end
  local lo, hi = range(values)

  return grids, lo, hi
end

local SIZE = WIDTH + 2 * MARGIN
local SCALE = WIDTH / math.sqrt(2)

-- Seen from tilt degrees above, turned around the z axis. Returns a function for the place and depth, bigger is nearer
local function projector(turn, tilt)
  local c, s = math.cos(math.rad(turn)), math.sin(math.rad(turn))
  local up, flat = math.cos(math.rad(tilt)), math.sin(math.rad(tilt))
  return function(u, v, w)  -- u, v from 0 to 1 along x and y, w from 0 to 1 along z
    u, v, w = u - 0.5, v - 0.5, (w - 0.5) * 0.7
    local right, away = u * c - v * s, u * s + v * c
    return SIZE / 2 + right * SCALE, SIZE / 2 - (away * flat + w * up) * SCALE, (w * flat - away * up) * SCALE
  end
end

-- The floor, the upright edge at the left, and what is written beside them
local function addFrame(d, project, lo, hi, from, to, addLine)
  local corners, left = {{0, 0}, {1, 0}, {1, 1}, {0, 1}}, nil
  for i, p in ipairs(corners) do
    local q = corners[i % 4 + 1]
    addLine({{p[1], p[2], 0}, {q[1], q[2], 0}}, GREY, 0.7)
    if not left or project(p[1], p[2], 0) < project(left[1], left[2], 0) then left = p end
  end
  addLine({{left[1], left[2], 0}, {left[1], left[2], 1}}, GREY, 0.7)
  local zx, bottom = project(left[1], left[2], 0)
  local _, top = project(left[1], left[2], 1)
  local step = niceStep(hi - lo) / 10
  addText(d, label(lo, step), zx - 3, bottom - FONT, 1)
  addText(d, label(hi, step), zx - 3, top - FONT * 0.7, 1)
  addText(d, "z", zx, top - FONT * 1.7, 0.5)
  step = niceStep(to - from) / 10
  for axis, name in ipairs({"x", "y"}) do
    local side = -1  -- the edge of the floor that is nearer to us
    local function at(t, away)
      local u, v = t, side < 0 and -away or 1 + away
      if axis == 2 then u, v = v, u end
      return project(u, v, 0)
    end
    local _, yNear = at(0.5, 0)
    side = 1
    local _, yFar = at(0.5, 0)
    side = yNear > yFar and -1 or 1
    for t, s in pairs({[0.05] = label(from, step), [0.5] = name, [0.95] = label(to, step)}) do
      local x, y = at(t, 0.07)
      addText(d, s, x, y - FONT * 0.7, 0.5)
    end
  end
end

local function surfaces(formulas, from, to, turn, tilt)
  local grids, lo, hi = sampleGrids(formulas, from, to)
  local project = projector(turn, tilt)
  local size, scale = SIZE, SCALE
  local pixels, depth = math.ceil(size * PIXELS), {}
  local function triangle(a, b, e)
    local area = (b[1] - a[1]) * (e[2] - a[2]) - (e[1] - a[1]) * (b[2] - a[2])
    if math.abs(area) < 1e-9 then return end
    for y = math.ceil(math.min(a[2], b[2], e[2]) * PIXELS), math.floor(math.max(a[2], b[2], e[2]) * PIXELS) do
      for x = math.ceil(math.min(a[1], b[1], e[1]) * PIXELS), math.floor(math.max(a[1], b[1], e[1]) * PIXELS) do
        local qx, qy = x / PIXELS, y / PIXELS
        local wb = ((qx - a[1]) * (e[2] - a[2]) - (e[1] - a[1]) * (qy - a[2])) / area
        local we = ((b[1] - a[1]) * (qy - a[2]) - (qx - a[1]) * (b[2] - a[2])) / area
        if wb >= 0 and we >= 0 and wb + we <= 1 then
          local z, k = a[3] + wb * (b[3] - a[3]) + we * (e[3] - a[3]), y * pixels + x
          if not depth[k] or z > depth[k] then depth[k] = z end
        end
      end
    end
  end
  for _, grid in ipairs(grids) do
    local function corner(i, j)
      local v = grid[i * (CELLS + 1) + j]
      if v and v >= lo and v <= hi then return {project(i / CELLS, j / CELLS, (v - lo) / (hi - lo))} end
    end
    for i = 0, CELLS - 1 do
      for j = 0, CELLS - 1 do
        local a, b, e, f = corner(i, j), corner(i + 1, j), corner(i + 1, j + 1), corner(i, j + 1)
        if a and b and e then triangle(a, b, e) end
        if a and e and f then triangle(a, e, f) end
      end
    end
  end

  local d = newDrawing(size, size)
  -- Hidden only if everything around is in front, else the outline of a peak would break up
  local function hidden(x, y, z)
    x, y, z = math.floor(x * PIXELS + 0.5), math.floor(y * PIXELS + 0.5), z + 0.02 * scale
    for ny = y - 2, y + 2, 2 do
      for nx = x - 2, x + 2, 2 do
        local front = depth[ny * pixels + nx]
        if not front or front <= z then return false end
      end
    end
    return true
  end

  -- Draws the visible pieces of a line given as {u, v, w} points
  local function addVisible(points, colour, width)
    local x, y = {}, {}
    local function flush()
      if #x > 2 or #points == 2 then addStroke(d, x, y, colour, width) end  -- no specks
      x, y = {}, {}
    end
    for i = 2, #points do
      local a, b = {project(table.unpack(points[i - 1]))}, {project(table.unpack(points[i]))}
      local n = math.max(1, math.ceil(math.max(math.abs(b[1] - a[1]), math.abs(b[2] - a[2])) / 1.5))
      for k = i == 2 and 0 or 1, n do
        local px, py, pz = a[1] + (b[1] - a[1]) * k / n, a[2] + (b[2] - a[2]) * k / n, a[3] + (b[3] - a[3]) * k / n
        if hidden(px, py, pz) then
          flush()
        else
          x[#x + 1], y[#y + 1] = px, py
        end
      end
    end
    flush()
  end

  addFrame(d, project, lo, hi, from, to, addVisible)

  for g, f in ipairs(formulas) do
    for line = 0, CELLS, EVERY do
      for axis = 1, 2 do
        local fixed = line / CELLS
        local function value(t)
          local u, v = t, fixed
          if axis == 2 then u, v = v, u end
          local w = f.value(from + (to - from) * u, from + (to - from) * v)
          return w and w >= lo - 1e-9 * (hi - lo) and w <= hi + 1e-9 * (hi - lo) and (w - lo) / (hi - lo) or nil
        end
        for _, part in ipairs(sample(value, 0, 1, CELLS, 0.5)) do
          for i, p in ipairs(part) do part[i] = axis == 1 and {p[1], fixed, p[2]} or {fixed, p[1], p[2]} end
          addVisible(part, COLOURS[(g - 1) % #COLOURS + 1], 0.5)
        end
      end
    end
  end
  return d
end

-- Returns the formulas, "y" or "z", and the range, or raises a message
local function parse(lines)
  local variables, formulas, kind, from, to = {}, {}, nil, nil, nil
  for _, line in ipairs(lines) do
    line = line:match("^%s*%((%s*[yz]%s*=.*)%)%s*$") or line  -- (y = x), brackets around it all
    local rest, a, b = line:match("^(.-)%s+from%s+(.-)%s+to%s+(.-)%s*$")
    if rest then
      from, to = calc.evaluate(a, variables), calc.evaluate(b, variables)
      if from >= to then error("the range must go from small to large", 0) end
    end
    local name, expression = (rest or line):match("^%s*([yz])%s*=%s*(.-)%s*$")
    if name then
      if kind and kind ~= name then error("select either y = ... or z = ..., not both", 0) end
      kind = name
      formulas[#formulas + 1] = {expression = expression}
    elseif line:find("%S") then
      local _, problem = calc.line(line, variables)
      if problem then error(line .. "   (" .. problem .. ")", 0) end
    end
  end
  if not kind then error("type a formula such as y = sin(x)/x, or z = sin(x)*cos(y) for a surface", 0) end
  if not from then
    from, to = kind == "y" and -10 or -5, kind == "y" and 10 or 5
  end

  for _, f in ipairs(formulas) do
    local value = calc.compile(f.expression)
    local message
    f.value = function(x, y)
      variables.x, variables.y = x, y
      local ok, v = pcall(value, variables)
      if not ok then  -- a hair further on, sin(x)/x at 0 has its value
        variables.x = x + (to - from) * 1e-6
        ok, v = pcall(value, variables)
      end
      if ok then return v end
      message = v
    end
    -- A typing mistake fails everywhere; a pole or the root of a negative number does not
    local found = false
    for i = 0, 40 do
      found = found or f.value(from + (to - from) * (i + 0.5) / 41, kind == "z" and from + (to - from) * ((i * 17 % 41) + 0.5) / 41 or nil) ~= nil
    end
    if not found then error(f.expression .. "   (" .. message .. ")", 0) end
  end
  return formulas, kind, from, to
end

-- lines: the typed lines. turn, tilt: degrees, for surfaces only.
-- Returns {strokes, width, height, surface}, or raises a message
function graph.build(lines, turn, tilt)
  local formulas, kind, from, to = parse(lines)
  local d = (kind == "y" and curves or surfaces)(formulas, from, to, turn, tilt or 30)
  d.surface = kind == "z"
  return d
end

-- For showing a surface while it is turned. Returns nil for curves, or a function that returns a drawing for
-- (turn, tilt) with faces = {{x, y, color}, ...}: to be filled and outlined in this order, the nearest last
function graph.view(lines)
  local formulas, kind, from, to = parse(lines)
  if kind == "y" then return nil end
  local grids, lo, hi = sampleGrids(formulas, from, to)
  local around = {}  -- the outline of a face, in grid cells
  for k = 0, EVERY - 1 do
    around[1 + k], around[1 + EVERY + k] = {k, 0}, {EVERY, k}
    around[1 + 2 * EVERY + k], around[1 + 3 * EVERY + k] = {EVERY - k, EVERY}, {0, EVERY - k}
  end
  return function(turn, tilt)
    local project, faces, d = projector(turn, tilt), {}, newDrawing(SIZE, SIZE)
    for g, grid in ipairs(grids) do
      for i = 0, CELLS - EVERY, EVERY do
        for j = 0, CELLS - EVERY, EVERY do
          local face = {x = {}, y = {}, color = COLOURS[(g - 1) % #COLOURS + 1], depth = 0}
          for _, p in ipairs(around) do
            local v = grid[(i + p[1]) * (CELLS + 1) + j + p[2]]
            if v and v >= lo and v <= hi then
              local x, y, z = project((i + p[1]) / CELLS, (j + p[2]) / CELLS, (v - lo) / (hi - lo))
              face.x[#face.x + 1], face.y[#face.y + 1], face.depth = x, y, face.depth + z
            end
          end
          if #face.x > 2 then
            face.depth = face.depth / #face.x
            faces[#faces + 1] = face
          end
        end
      end
    end
    table.sort(faces, function(a, b) return a.depth < b.depth end)
    d.faces = faces
    addFrame(d, project, lo, hi, from, to, function(points, colour, width)
      local ax, ay = project(table.unpack(points[1]))
      local bx, by = project(table.unpack(points[2]))
      addStroke(d, {ax, bx}, {ay, by}, colour, width)
    end)
    return d
  end
end

return graph
