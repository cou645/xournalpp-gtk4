-- Run in this folder: lua5.4 test.lua
local calc = require("calc")

local function check(line, expected, variables)
  local answer, problem = calc.line(line, variables or {})
  local got = answer or problem
  assert(got == expected, ("%s: expected %s, got %s"):format(line, expected, got))
end

for line, expected in pairs({
  ["12*(3+4)"] = "= 84", ["12*(3+4) ="] = "84", ["0.1+0.2"] = "= 0.3", ["10/3"] = "≈ 3.33333333333",
  ["-2^2"] = "= -4", ["2^3^2"] = "= 512", ["2^-1"] = "= 0.5", ["1-2-3"] = "= -4", ["8/4/2"] = "= 1",
  ["3 x 4 x 5"] = "= 60", ["6×7÷2−1"] = "= 20", ["2(3+4)(1+1)"] = "= 28", ["√16+3²"] = "= 13", ["-(-3)"] = "= 3",
  ["100+20%"] = "= 120", ["100-10%-10%"] = "= 81", ["20% of 50"] = "= 10", ["5*10%"] = "= 0.5", ["100+2*10%"] = "= 100.2",
  ["1,234,567+1"] = "= 1234568", ["1,000.5*2"] = "= 2001", ["3,5+1"] = "use a point for decimals: 3,5",
  ["1234567890.12+0"] = "= 1234567890.12", ["2^100"] = "≈ 1.26765060023×10^30", ["1/10^20"] = "= 1×10^-20",
  ["sin(pi)"] = "= 0", ["sin(30°)"] = "= 0.5", ["sin(pi/2)^2"] = "= 1", ["tan(90°)"] = "no real answer",
  ["log(1000)"] = "= 3", ["ln(e)"] = "= 1", ["ln(0)"] = "no real answer", ["sqrt(-1)"] = "no real answer",
  ["1/0"] = "division by zero", ["0^-1"] = "division by zero", ["10^999"] = "the answer is too large",
  ["0*(-1)"] = "= 0", ["2 3"] = "unexpected 3", ["1.2.3"] = "unexpected 0.3", ["(1+2"] = "a bracket is not closed",
  ["1+2)"] = "unexpected )", ["1+"] = "the sum is not finished", ["foo+1"] = "unknown: foo", ["1+2=3"] = "there is already an answer after the =",
  ["pi = 3"] = "pi already has a meaning", ["os.exit()"] = "cannot read \".\"", ["£5+1"] = "cannot read \"£\"",
}) do check(line, expected) end

local v = {}
check("r = 3", nil, v)
check("area = pi*r^2", "≈ 28.2743338823", v)
check("2r + area - area", "= 6", v)
for _, s in ipairs({"= 84", "≈ 3.33", "84", "= -1.5", "= 1×10^-20"}) do assert(calc.isAnswer(s), s) end
for _, s in ipairs({"= x", "12*3", "-", ""}) do assert(not calc.isAnswer(s), s) end
assert(not pcall(calc.evaluate, ("("):rep(1e6), {}))

local graph = require("graph")
local function curve(d)  -- the coloured strokes
  local parts = {}
  for _, s in ipairs(d.strokes) do if s.color ~= 0x555555 then parts[#parts + 1] = s end end
  return parts
end
local function fails(message, ...)
  local ok, problem = pcall(graph.build, {...}, 30)
  assert(not ok and problem:find(message, 1, true), ("expected %s, got %s"):format(message, problem))
end
assert(#curve(graph.build({"y = sin(x)/x"})) == 1)                 -- no gap at 0
assert(#curve(graph.build({"y = 1/x"})) == 2)                      -- not joined across the pole
assert(#curve(graph.build({"y = atan(1/x)"})) == 2)                -- nor across a jump
assert(#curve(graph.build({"y = tan(x) from -pi to pi"})) == 3)
assert(#curve(graph.build({"(z = sin(x)*cos(y))"}, 30)) > 0)
assert(#curve(graph.build({"a = 2", "y = a*x", "y = x^2"})) == 2)
local root = curve(graph.build({"y = sqrt(x)"}))[1]
assert(math.abs(root.x[1] - 154) < 0.01 and math.abs(root.y[1] - 204) < 0.1)  -- starts exactly at 0, 0
for _, formula in ipairs({"y = 5", "y = x^3", "y = exp(x)", "y = ln(x)", "z = sin(x)*cos(y)", "z = 1/(x*y)", "z = 1", "z = sqrt(9-x^2-y^2)"}) do
  for turn = 10, 350, 85 do
    local d = graph.build({formula}, turn)
    assert(#curve(d) > 0, formula)
    for _, s in ipairs(d.strokes) do
      assert(#s.x == #s.y)
      for i = 1, #s.x do assert(s.x[i] >= 0 and s.x[i] <= d.width and s.y[i] >= 0 and s.y[i] <= d.height, formula) end
    end
  end
end
for tilt = 5, 90, 17 do
  local d, view = graph.build({"z = sin(x)*cos(y)"}, 40, tilt), graph.view({"z = sin(x)*cos(y)"})(40, tilt)
  assert(#curve(d) > 0 and #view.faces == 400)
  for _, list in ipairs({d.strokes, view.strokes, view.faces}) do
    for _, s in ipairs(list) do
      for i = 1, #s.x do assert(s.x[i] >= 0 and s.x[i] <= d.width and s.y[i] >= 0 and s.y[i] <= d.height) end
    end
  end
  for i = 2, #view.faces do assert(view.faces[i - 1].depth <= view.faces[i].depth) end
end
assert(graph.view({"y = x"}) == nil)
assert(#graph.view({"z = sqrt(9-x^2-y^2)"})(30, 30).faces < 400)  -- nothing outside of the dome
for _, formula in ipairs({"y = x*1.5e-20", "y = x*3.7e20", "z = x*1e-9", "y = x from 0.0012 to 0.0034"}) do  -- labels in all their forms
  for _, s in ipairs(graph.build({formula}, 30).strokes) do assert(math.min(table.unpack(s.x)) >= 0, formula) end
end
fails("unknown: foo", "y = foo*x")
fails("unknown: y", "y = x*y")
fails("no real answer", "y = sqrt(-1-x^2)")
fails("small to large", "y = x from 5 to 1")
fails("not both", "y = x", "z = x")
fails("type a formula", "12*3")
fails("the sum is not finished", "y =")
print("calculator and graphs: all tests pass")
