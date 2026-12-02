-- title:  PSP check
-- author: PSPURP contributors
-- script: lua
-- Shows: runs (pmem), buttons held, time(), both screen layers (layer 1 box top right), a tone on A.
local runs = pmem(0) + 1
pmem(0, runs)
local t = 0
function TIC()
  cls(1)
  for i = 0, 15 do rect(i * 15, 100, 15, 36, i) end
  print("runs " .. runs, 10, 10, 12)
  print("frame " .. t .. "  time " .. (time() // 1), 10, 20, 12)
  local s = ""
  for b = 0, 7 do if btn(b) then s = s .. b .. " " end end
  print("btn " .. s, 10, 30, 12)
  if btnp(4) then sfx(0, "C-4", 20) end
  circ(120 + math.sin(t / 20) * 60, 70, 10, 6)
  vbank(1)
  cls(0)
  rect(200, 10, 30, 30, 3)
  print("ovr", 204, 22, 12)
  vbank(0)
  t = t + 1
end
