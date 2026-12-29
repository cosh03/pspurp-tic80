-- title:  Lua OOM check
-- author: PSPURP contributors
-- script: lua
-- Fills the Lua heap until "not enough memory" (mixed big strings = malloc blocks, small tables/strings = slab
-- blocks), then, still near-full, shrinks big tables and re-loads code (rehash and parser shrink a malloc block
-- into a slab size class, the allocator's OOM path), frees everything and checks a fixed workload's checksum.
-- First traces "oomtest small_peak_kb=<kb>" (small objects until OOM), then "oomtest round <k> fills=<n> shrinks=<s> errs=<e> sum=<checksum>" per round, then "oomtest done ok"
-- (or "oomtest BAD ..."). A heap corruption shows as a crash, a hang or a wrong/changing sum.
local ROUNDS, round, bad = 8, 0, false
local function work()
  local t, s = {}, 0
  for i = 1, 5000 do t[i] = i * 3 end
  for i = 1, 5000, 7 do t["k" .. i] = i end
  for k, v in pairs(t) do s = (s + v) % 1000003 end
  local parts = {}
  for i = 1, 300 do parts[i] = string.format("%d", i) end
  return (s * 31 + #table.concat(parts, ",")) % 1000003
end
local want = work()
local function fill(keep)
  local i = 0
  while true do
    i = i + 1
    keep[#keep + 1] = string.rep(string.char(65 + i % 26), 2048 + (i * 523) % 30000)
    local t = {}
    for j = 1, (i % 40) + 1 do t[j] = j end
    keep[#keep + 1] = t
    keep[#keep + 1] = ("s%d"):format(i):rep(1 + i % 60)
  end
end
local function shrink1(keep, r)
  local t = {}
  for i = 1, 256 + r * 16 do t[i] = i end        -- array part: a malloc block (>2 KB)
  keep[#keep + 1] = t
  for i = 20 + r, #t do t[i] = nil end
  t.x = 1; t.y = 2                              -- rehash: array shrinks into a slab class
  local f = load("local a = {" .. ("1,"):rep(200 + r * 10) .. "} return #a")
  if f then f() end
end
-- pcall itself is not protected (it may grow the CallInfo list), so the caller leaves a few hundred KB free first
local function shrinks(keep)
  local n, e = 0, 0
  for r = 1, 40 do
    if pcall(shrink1, keep, r) then n = n + 1 else e = e + 1 end
    if r % 8 == 0 then keep[#keep] = nil end      -- give back a little so later shrinks can partly succeed
  end
  return n, e
end
-- Peak Lua memory with small objects only (slab blocks): how much of the heap the slab allocator can hand out.
-- Traced once as "oomtest small_peak_kb=<kb>"; compare builds (one 16 KB-aligned malloc per slab page used to waste
-- about half the heap in alignment gaps).
local function smallpeak()
  local keep, peak = {}, 0
  pcall(function()
    local i = 0
    while true do
      i = i + 1
      keep[i] = {i, i + 1, i + 2}
      if i % 4096 == 0 then peak = collectgarbage("count") end
    end
  end)
  peak = math.max(peak, collectgarbage("count"))
  keep = nil
  collectgarbage("collect")
  return peak
end
function TIC()
  if round >= ROUNDS then return end
  if round == 0 then trace(("oomtest small_peak_kb=%d"):format(smallpeak() // 1)) end
  round = round + 1
  local keep = {}
  local ok, err = pcall(fill, keep)
  local fills = #keep
  for i = 1, 60 do keep[#keep] = nil end         -- ~20 big strings: room for TIC itself, heap still near-full
  collectgarbage("collect")                      -- free them now: the emergency GC shrank the Lua stack, and growing it
                                                 -- again (calling shrinks) is an allocation outside any pcall
  local s, e = shrinks(keep)
  keep = nil
  collectgarbage("collect")
  local got = work()
  if ok or not tostring(err):find("memory") or got ~= want then bad = true end
  trace(("oomtest round %d fills=%d shrinks=%d errs=%d sum=%d%s"):format(round, fills, s, e, got,
    got ~= want and (" want=" .. want) or ""))
  if round == ROUNDS then trace(bad and "oomtest BAD" or "oomtest done ok") end
  cls(0); print(("oomtest %d/%d"):format(round, ROUNDS), 80, 60, 12)
end
