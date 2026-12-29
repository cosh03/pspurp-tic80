-- title:  color args
-- author: PSPURP contributors
-- script: lua
-- Checks the color argument conversion of the draw API (getLuaColor): integers, floats (truncated), negatives,
-- values above 2^24 and 2^31, packed fill colors (pattern bit 0 at x%4==0, y%4==0). Expected values are what
-- desktop TIC-80 draws ((u32)(s64) of a double). PASS: exit(); FAIL: error with the first mismatch.
local cases = {
  {7, 7}, {7.0, 7}, {7.9, 7}, {5.5, 5}, {0x0105, 5}, {0x10005, 5}, {16842759, 7},
  {1e9, 10}, {3e9, 14}, {-1.0, 15}, {-1, 15}, {-2.5, 14}, {2147483651.0, 0}, {12 // 1, 12}, {12 / 1, 12},
}
local done = false
function TIC()
  if done then return end
  cls(9)
  for i, c in ipairs(cases) do
    local x = (i - 1) * 4
    rect(x, 0, 1, 1, c[1])
    line(x, 4, x, 4, c[1])
    circ(x, 8, 0, c[1])
  end
  for i, c in ipairs(cases) do
    local x = (i - 1) * 4
    for _, y in ipairs({0, 4, 8}) do
      local got = pix(x, y)
      if got ~= c[2] then error(string.format("colorargs FAIL case %d (%s) y=%d: got %d want %d", i, tostring(c[1]), y, got, c[2])) end
    end
  end
  done = true
  print("colorargs PASS", 10, 60, 12)
  trace("colorargs PASS")
  exit()
end
