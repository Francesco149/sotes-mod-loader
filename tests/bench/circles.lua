-- tests/bench/circles.lua — magic circles + a crowd: the wide-pen paths (core/gdifast.c) against each other inside ONE
-- fight: gdi = GDI strokes them, asks = spans, the DC's state asked per stroke (0.1.x), now = spans, asked once per session.
-- Through the dev server, in a room where a fight is allowed:  send this file, wait ~40 s, then
-- `return _G.bench.report()`.  Needs api 1.20 (mod.gfx.gdifast).  `return _G.bench.stop()` ends it.
-- Uncapped (no vsync, interpolation at 500): the frame time is the work, not the display.
local ffi = require("ffi")
pcall(ffi.cdef, "int __stdcall QueryPerformanceCounter(int64_t*); int __stdcall QueryPerformanceFrequency(int64_t*);")
local q = ffi.new("int64_t[1]"); ffi.C.QueryPerformanceFrequency(q); local F = tonumber(q[0]) / 1000
local function now() ffi.C.QueryPerformanceCounter(q) return tonumber(q[0]) / F end
local A, R, gfx = mod.game.actors, mod.game.roster, mod.gfx
local CODES = _G.BENCH_CODES or { 51121, 51082, 51241, 51041 }   -- Mage Org, Mage Ghost, Baby Mage, Mage Merkid
local WANT = _G.BENCH_N or 16
local MODES = _G.BENCH_MODES or { 2, 0, 1 }
local NAME = { [0] = "gdi ", [1] = "asks", [2] = "now " }
local B = { [0] = {}, [1] = {}, [2] = {}, at = 1, n = 0, mine = {} }
gfx.gdifast(MODES[1])
_G.bench = B
gfx.apply{ vsync = false, fps = "500" }
local function crowd()
  local have = 0
  for _, a in ipairs(A.list()) do
    if B.mine[a.slot] == a.code then have = have + 1; local _, m = A.hp(a.slot); if m then A.set_hp(a.slot, m) end end
  end
  for i = have + 1, WANT do
    local code = CODES[(i - 1) % #CODES + 1]
    local s = A.spawn(code, { dx = (i % 2 == 0 and 1 or -1) * (5000 + (i % 8) * 2500), dy = 0 })
    if s then B.mine[s] = code end
  end
  B.have = have
end
local KIND = { "arc_wide", "arc_thin", "line_wide", "line_thin", "dc", "text" }
local last, lk
mod.on_frame(function()
  if B.done then return end
  B.n = B.n + 1
  local t = now()
  local _, k = gfx.gdifast()
  if last and B.n > 300 and B.n % 40 > 2 then       -- not the frames around a switch
    local l = B[MODES[B.at]]
    if #l < 20000 then
      local r = { t - last }
      for i, n in ipairs(KIND) do r[2 * i] = k[n][1] - lk[n][1]; r[2 * i + 1] = k[n][2] - lk[n][2] end
      l[#l + 1] = r
    end
  end
  if B.n % 40 == 0 then B.at = B.at % #MODES + 1; gfx.gdifast(MODES[B.at]) end
  if B.n % 120 == 1 then crowd() end
  if B.n % 20 == 1 then for _, m in ipairs(R.members()) do pcall(R.set, m.code, { hp = m.hp_max, mp = m.mp_max }) end end
  last, lk = now(), k
end)
local function stat(l, lo, hi)                        -- frames with lo..hi arcs
  local d, sum = {}, {}
  for i = 2, 13 do sum[i] = 0 end
  for _, r in ipairs(l) do
    local arcs = r[3] + r[5]
    if arcs >= lo and arcs <= hi then d[#d + 1] = r[1]; for i = 2, 13 do sum[i] = sum[i] + r[i] end end
  end
  if #d < 20 then return "-" end
  table.sort(d)
  local s = 0 for _, x in ipairs(d) do s = s + x end
  local o = { ("n %5d  frame %6.2f  median %6.2f  p95 %6.2f  p99 %6.2f  |"):format(#d, s / #d, d[math.ceil(#d / 2)], d[math.ceil(#d * .95)], d[math.ceil(#d * .99)]) }
  for i, n in ipairs(KIND) do o[#o + 1] = ("%s %.2f/%d"):format(n, sum[2 * i] / #d, sum[2 * i + 1] / #d + 0.5) end
  return table.concat(o, "  ")
end
function B.report()
  local o = { ("crowd %s, actors %d, view %d, client %dx%d; ms per frame, GDI kinds as ms/calls"):format(tostring(B.have), #A.list(), gfx.info().view_w, gfx.info().client_w, gfx.info().client_h) }
  for _, b in ipairs{ { "no circles", 0, 0 }, { "1-3 circles", 1, 48 }, { "4-7", 49, 112 }, { "8+", 113, 1e9 } } do
    o[#o + 1] = b[1]
    for _, m in ipairs(MODES) do o[#o + 1] = "   " .. NAME[m] .. " " .. stat(B[m], b[2], b[3]) end
  end
  return table.concat(o, "\n")
end
function B.stop()
  B.done = true; gfx.gdifast(2)
  for s in pairs(B.mine) do pcall(A.remove, s) end
  return B.report()
end
return "running"
