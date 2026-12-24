-- bigarea — `rooms` custom rooms (600001 ..) in a grid W wide: zone 1 / 2 = the walk-in doors left / right, 3 / 4 = press-Up
-- doors to the row above / below.  The first `maps` rooms have a map resource of their own, the rest share the first one.
local MAPS, MAP = mod.game.maps, mod.game.map
local N, own = mod.config.get('rooms'), mod.config.get('maps')
if own == 0 then own = N end
local BASE, DATA, UPSRC = 600000, 30000, 1048                             -- (UPSRC: a map with an Up door)
local LIKE, SRC = 250240, 2014                                            -- a small room with a door at each end
if not MAPS.read(SRC) then LIKE, SRC = 250190, 1085 end                    -- (the 2012 edition doesn't have that one)
local W = math.ceil(math.sqrt(N))
local B = { N = N, W = W, BASE = BASE, LIKE = LIKE, rooms = 0, exits = 0, refused = {} }
_G.bigarea = B

local m = assert(MAPS.read(SRC))
local up = assert(MAPS.read(UPSRC)):find(function(o) return o.rec[5] == 70102 end)
m:filter(function(o) return o.rec[5] == 70101 end)
assert(#m.objs == 2 and up, 'bigarea: not the map it was')
table.sort(m.objs, function(a, b) return a.rec[2] < b.rec[2] end)
for z = 1, 2 do m.objs[z].A[1] = z end
for z = 3, 4 do
  local d = MAPS.clone(up)
  d.rec[1], d.rec[2], d.rec[3], d.A[1] = m:next_id(), (z == 3 and 8 or 14) * 32, m.objs[1].rec[3], z
  m:add(d)
end
local bytes = m:serialize()
B.bytes = #bytes
local t0 = os.clock()
for i = 1, own do
  local ok, why = MAPS.define(DATA + i, bytes, 'bigarea')
  if not ok then B.refused[#B.refused + 1] = 'map ' .. i .. ': ' .. tostring(why) break end
  B.maps = i
end
function B.add(i)
  local ok, why = MAP.add_room { key = BASE + i, like = LIKE, map = DATA + (i <= (B.maps or 0) and i or 1), town = false }
  if ok then B.rooms = B.rooms + 1 else B.refused[#B.refused + 1] = 'room ' .. i .. ': ' .. tostring(why) end
  return ok, why
end
function B.link(i, zone, to, gate)
  if to < 1 or to > N then return end
  local ok, why = MAP.set_exit(BASE + i, zone, BASE + to, gate)
  if ok then B.exits = B.exits + 1 else B.refused[#B.refused + 1] = 'exit ' .. i .. '/' .. zone .. ': ' .. tostring(why) end
end
for i = 1, N do if not B.add(i) then break end end
for i = 1, N do
  if (i - 1) % W > 0 then B.link(i, 1, i - 1, 2) end
  if i % W > 0 then B.link(i, 2, i + 1, 1) end
  B.link(i, 3, i - W, 4)
  B.link(i, 4, i + W, 3)
end
B.ms = (os.clock() - t0) * 1000
mod.log(('bigarea: %d rooms, %d exits, %d maps of %d B, %.0f ms, %d refused%s'):format(B.rooms, B.exits, B.maps or 0, B.bytes, B.ms,
  #B.refused, B.refused[1] and (' (' .. B.refused[1] .. ')') or ''))
