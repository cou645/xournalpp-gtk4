-- Works out one typed line. Own parser on purpose: text from a document must never run as Lua code.
local calc = {}

local function real(v)
  if v ~= v then error("no real answer", 0) end
  if v == math.huge or v == -math.huge then error("the answer is too large", 0) end
  return v
end

local function snap(v) return math.abs(v) < 1e-15 and 0.0 or v end  -- sin(pi) is 0, not 1.2e-16

local functions = {
  sqrt = math.sqrt, abs = math.abs, exp = math.exp,
  sin = function(v) return snap(math.sin(v)) end,
  cos = function(v) return snap(math.cos(v)) end,
  tan = function(v)
    if snap(math.cos(v)) == 0 then error("no real answer", 0) end
    return snap(math.tan(v))
  end,
  asin = math.asin, acos = math.acos, atan = math.atan,
  ln = function(v) return v > 0 and math.log(v) or 0 / 0 end,
  log = function(v) return v > 0 and math.log(v, 10) or 0 / 0 end,
}
local constants = {pi = math.pi, e = math.exp(1)}

local symbols = {
  ["×"] = "*", ["·"] = "*", ["÷"] = "/", ["−"] = "-", ["–"] = "-", ["²"] = "^2", ["³"] = "^3",
  ["π"] = " pi ", ["√"] = " sqrt ", ["°"] = "*(pi/180)", ["\u{a0}"] = " ",
}

local function tokenize(s)
  for from, to in pairs(symbols) do s = s:gsub(from, to) end
  s = s:gsub("(%d%s*)[xX](%s*%f[%d])", "%1*%2")  -- 3 x 4
  local tokens, i = {}, 1
  while true do
    i = s:find("%S", i)
    if not i then return tokens end
    local number = s:match("^%d[%d,]*%.?%d*", i) or s:match("^%.%d+", i)
    if number then
      number = number .. (s:match("^[eE][+-]?%d+", i + #number) or "")
      i = i + #number
      if number:find(",") then
        local whole = number:match("^[%d,]+")
        if not ("," .. whole):gsub("^,%d%d?%d?,", ","):gsub(",%d%d%d", ""):match("^$") then
          error("use a point for decimals: " .. number, 0)
        end
        number = number:gsub(",", "")
      end
      tokens[#tokens + 1] = tonumber(number) + 0.0
    else
      local token = s:match("^%a[%w_]*", i) or s:match("^[%+%-%*/%^%(%)%%]", i)
      if not token then error("cannot read \"" .. s:match("^" .. utf8.charpattern, i) .. "\"", 0) end
      i = i + #token
      tokens[#tokens + 1] = token == "of" and "*" or token
    end
  end
end

-- Returns a function that gives the value of an expression for a table of variables, or raises a message
function calc.compile(s)
  local tokens, pos, variables = tokenize(s), 1, nil
  local sum, unary

  local function accept(token)
    if tokens[pos] == token then pos = pos + 1 return true end
  end
  local function isName(token) return type(token) == "string" and token:find("^%a") end

  local function primary()
    local token = tokens[pos]
    pos = pos + 1
    if type(token) == "number" then return token end
    if token == "(" then
      local v = sum()
      if not accept(")") then error("a bracket is not closed", 0) end
      return v
    end
    if isName(token) then
      local f = functions[token]
      if f then return real(f(tokens[pos] == "(" and primary() or unary())) end
      return variables[token] or constants[token] or error("unknown: " .. token, 0)
    end
    error(token and "unexpected " .. token or "the sum is not finished", 0)
  end

  function unary()
    if accept("-") then return -unary() end
    if accept("+") then return unary() end
    local v = primary()
    if accept("^") then
      local power = unary()
      if v == 0 and power < 0 then error("division by zero", 0) end
      v = real(v ^ power)
    end
    return v
  end

  -- The second result says whether this is just a percentage
  local function product()
    local function factor()
      local v, percent = unary(), false
      while accept("%") do v, percent = v / 100, true end
      return v, percent
    end
    local v, percent = factor()
    while true do
      if accept("/") then
        local by = factor()
        if by == 0 then error("division by zero", 0) end
        v = v / by
      elseif accept("*") or tokens[pos] == "(" or isName(tokens[pos]) then  -- 2pi, 3(4+5)
        v = v * factor()
      else
        return real(v), percent
      end
      percent = false
    end
  end

  function sum()
    local v = product()
    while true do
      local sign = accept("+") and 1 or accept("-") and -1
      if not sign then return real(v) end
      local by, percent = product()
      v = v + sign * (percent and v * by or by)  -- 100 + 20% is 120, as on a pocket calculator
    end
  end

  return function(vars)
    pos, variables = 1, vars
    local v = sum()
    if tokens[pos] then error("unexpected " .. tostring(tokens[pos]):gsub("%.0$", ""), 0) end
    return v
  end
end

function calc.evaluate(s, variables) return calc.compile(s)(variables) end

-- Returns the number as text, and whether it had to be rounded
function calc.format(v)
  v = v + 0.0  -- no "-0"
  if v == math.floor(v) and math.abs(v) < 1e15 then return string.format("%.0f", v), false end
  local s = string.format("%.12g", v):gsub(",", ".")  -- some languages print a decimal comma
  local rounded = math.abs(tonumber(s) - v) > 1e-14 * math.abs(v)
  return (s:gsub("e%+?(-?)0*(%d+)$", "×10^%1%2")), rounded
end

-- Is this text an answer written by calc.line()?
function calc.isAnswer(s)
  s = s:gsub("^= ", ""):gsub("^≈ ", ""):gsub("×10^", "e")
  return s:find("^%-?%d+%.?%d*$") ~= nil or s:find("^%-?%d+%.?%d*e%-?%d+$") ~= nil
end

-- Works out a line, remembering "name = value" in variables.
-- Returns the text to write beside it, nil if there is nothing to add, or nil and what is wrong
function calc.line(s, variables)
  s = s:match("^%s*(.-)%s*$")
  if s == "" or calc.isAnswer(s) then return nil end
  local open = s:match("^(.-)%s*=$")
  s = open or s
  local name, rest = s:match("^(%a[%w_]*)%s*=%s*(.*)$")
  if name and (functions[name] or constants[name] or name == "of") then
    return nil, name .. " already has a meaning"
  end
  s = rest or s
  if s:find("=") then return nil, "there is already an answer after the =" end

  local ok, v = pcall(calc.evaluate, s, variables)
  if not ok then return nil, v end
  if name then variables[name] = v end
  local text, rounded = calc.format(v)
  if name and not open and calc.isAnswer(s) then return nil end  -- r = 3
  return open and text or (rounded and "≈ " or "= ") .. text
end

return calc
