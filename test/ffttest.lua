-- title:  FFT check
-- author: PSPURP contributors
-- script: lua
-- Pokes a sine into sound channel 0 (440 Hz for 3 s, then 1000 Hz) and shows the fft*/vqt* peaks.
-- Expected: fft peak bin 20 (440 Hz) then 47; vqt peak bin 54 (A4) then 68-69. The synth rounds the period: "1000 Hz" plays 1020 Hz.
local t = 0
for i = 0, 31 do  -- 4-bit sine waveform, 2 samples per byte (channel 0 waveform at 0xFF9E)
  poke4(0xFF9E * 2 + i, 8 + math.floor(7.5 * math.sin(i / 32 * 2 * math.pi) + 0.5))
end
local function argmax(f, n)
  local bi, bv = 0, -1
  for i = 0, n - 1 do local v = f(i) if v > bv then bi, bv = i, v end end
  return bi, bv
end
function TIC()
  local hz = t < 180 and 440 or 1000
  poke(0xFF9C, hz & 0xff); poke(0xFF9D, (hz >> 8) | (15 << 4))
  for i = 0, 31 do poke4(0xFF9E * 2 + i, 8 + math.floor(7.5 * math.sin(i / 32 * 2 * math.pi) + 0.5)) end
  cls(0)
  print("tone " .. hz .. " Hz  t " .. t, 4, 4, 12)
  local y = 14
  for _, n in ipairs({"fft", "ffts", "fftr", "fftrs"}) do
    local f = _G[n]
    local b, v = argmax(function(i) return f(i) end, 1024)
    print(string.format("%-6s peak %4d  %.3f", n, b, v), 4, y, 11); y = y + 8
  end
  print(string.format("fft(0,1023) %.3f", fft(0, 1023)), 4, y, 11); y = y + 8
  for _, n in ipairs({"vqt", "vqts", "vqtr", "vqtrs", "vqtw", "vqtsw", "vqtrw", "vqtrsw"}) do
    local f = _G[n]
    local b, v = argmax(function(i) return f(i) end, 120)
    print(string.format("%-6s peak %3d  %.3f", n, b, v), 4, y, 6); y = y + 8
  end
  for i = 0, 239 do
    local v = fft(i // 2)
    line(i, 135, i, 135 - math.min(v, 1) * 30, 3)
  end
  t = t + 1
end
