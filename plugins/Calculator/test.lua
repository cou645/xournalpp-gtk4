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
print("calculator: all tests pass")
