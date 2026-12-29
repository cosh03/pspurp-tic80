-- title:  VM opcode check
-- author: PSPURP contributors
-- script: lua
-- Runs every Lua 5.3 opcode (int/float arithmetic, bitwise, compare, tables, closures, varargs, for loops,
-- generic for, metamethods, coroutines, pcall/error, tail calls), folds the results into a checksum and
-- prints and traces "vmops <checksum> <count>". Compare the line between builds (e.g. threaded vs switch
-- dispatch: LUA_PSP_GOTO / -DLUA_PSP_SWITCH, on the host with tools/bench/hostrun or in PPSSPP).
local acc, n = 0, 0
local function mix(v)
  n = n + 1
  local t = math.type(v)
  if t == "integer" then acc = (acc * 31 + v) & 0x7fffffff
  elseif t == "float" then
    if v ~= v then acc = (acc * 31 + 7) & 0x7fffffff
    elseif v == math.huge or v == -math.huge then acc = (acc * 31 + (v > 0 and 11 or 13)) & 0x7fffffff
    else acc = (acc * 31 + math.floor(v * 1000) % 1000003) & 0x7fffffff end
  elseif type(v) == "boolean" then acc = (acc * 31 + (v and 3 or 5)) & 0x7fffffff
  elseif type(v) == "string" then for i = 1, #v do acc = (acc * 31 + v:byte(i)) & 0x7fffffff end
  elseif v == nil then acc = (acc * 31 + 17) & 0x7fffffff
  else acc = (acc * 31 + 19) & 0x7fffffff end
end
G_up = 5                                     -- SETTABUP / GETTABUP
local function run()
  local a, b, c = 7, 3, nil                  -- LOADK LOADNIL
  local x, y = 7.5, -2.25
  mix(a + b) mix(a - b) mix(a * b) mix(a / b) mix(a % b) mix(-a % b) mix(a % -b) mix(a // b) mix(-a // b)
  mix(a ^ 2) mix(x + y) mix(x - y) mix(x * y) mix(x / y) mix(x % y) mix(y % x) mix(x // y) mix(y // 1)
  mix(-a) mix(-x) mix(a & 6) mix(a | 8) mix(a ~ 5) mix(a << 3) mix(a >> 1) mix(~a) mix(6.0 & 3)
  mix(1 / 0) mix(-1 / 0) mix(0 / 0) mix(5 % 0.0) mix(5.5 % math.huge) mix(-5.5 % math.huge)
  mix(not a) mix(not c) mix(a == b) mix(a ~= b) mix(a < b) mix(a <= b) mix(x > y) mix(x >= y)
  mix(a == 7.0) mix("a" < "b") mix("abc" .. 12 .. 1.5) mix(#"hello")
  mix(c and 1 or 2) mix(a and b) mix(c or a)  -- TEST / TESTSET
  local t = {1, 2, 3, n = "x", [10] = 4.5}   -- NEWTABLE SETLIST SETTABLE
  t.k = a; t[2] = t[2] + 1; mix(t.k) mix(t[2]) mix(#t) mix(t.n) mix(t[10]) mix(t[10.0]) mix(t[1.0])
  local big = {}
  for i = 1, 120 do big[i] = i * i end      -- FORPREP FORLOOP (int)
  local s = 0
  for i = #big, 1, -3 do s = s + big[i] end
  mix(s)
  local fs = 0
  for f = 0.5, 3, 0.25 do fs = fs + f end    -- float loop
  mix(fs)
  local lst = {table.unpack(big, 1, 60)}     -- SETLIST over several batches (50 per batch)
  mix(#lst) mix(lst[55])
  local keys = 0
  for k, v in pairs({a = 1, b = 2, c = 3}) do keys = keys + v end   -- TFORCALL TFORLOOP
  for i, v in ipairs(lst) do keys = keys + v end
  mix(keys)
  local up = 0                               -- CLOSURE GETUPVAL SETUPVAL
  local function inc(d) up = up + d; return up end
  inc(3) inc(4) mix(up) mix(G_up) G_up = G_up + 1 mix(G_up)
  local function va(...)                     -- VARARG
    local p, q = ...
    return select("#", ...), p, q, ...
  end
  mix(select(1, va(1, nil, 3))) mix(select(4, va(1, 2, 3)))
  local obj = {v = 2}                        -- SELF
  function obj:get(m) return self.v * m end
  mix(obj:get(21))
  local function fact(k, r) if k <= 1 then return r end return fact(k - 1, r * k) end   -- TAILCALL
  mix(fact(10, 1))
  local mt = {__add = function(p, q) return p.v + q.v end, __eq = function() return true end,
              __lt = function(p, q) return p.v < q.v end, __le = function(p, q) return p.v <= q.v end,
              __concat = function(p, q) return "cat" end, __len = function() return 42 end,
              __index = function(_, k) return k .. "!" end, __call = function(_, z) return z * 2 end,
              __unm = function() return -1 end, __mod = function() return 9 end, __idiv = function() return 8 end}
  local m1, m2 = setmetatable({v = 1}, mt), setmetatable({v = 2}, mt)
  mix(m1 + m2) mix(m1 == m2) mix(m1 < m2) mix(m1 <= m2) mix(m1 .. m2) mix(#m1) mix(m1.zz) mix(m1(4))
  mix(-m1) mix(m1 % 2) mix(m1 // 2)
  local co = coroutine.wrap(function(p)      -- luaV_execute re-entry, yields
    local r = coroutine.yield(p + 1)
    for i = 1, 3 do r = r + coroutine.yield(i) end
    return r * 10
  end)
  mix(co(1)) mix(co(10)) mix(co(1)) mix(co(1)) mix(co(1))
  local ok, err = pcall(function() local z = nil; return z.field end)
  mix(ok) mix(type(err))
  ok, err = pcall(error, {code = 5})
  mix(ok) mix(err.code)
  local deep = 0
  local function rec(d) if d == 0 then return 0 end return 1 + rec(d - 1) end   -- CALL/RETURN depth
  mix(rec(150))
  local str = ""
  for w in ("one two three"):gmatch("%a+") do str = str .. w:upper() end
  mix(str)
  local w = 0
  while w < 1000 do w = w + 7 end            -- JMP loop
  mix(w)
  repeat w = w - 13 until w < 0
  mix(w)
  local i2f = 0
  for i = 1, 200 do i2f = i2f + (i * 0.1) // 1 + i % 7 + (i // 3) end
  mix(i2f)
end
run()
local result = string.format("vmops %d %d", acc, n)
trace(result)
function TIC()
  cls(0)
  print(result, 10, 10, 12)
end
