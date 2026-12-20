-- a coroutine that touches FFI, then yields, on every presented frame (what nav's world map painter does for a while)
local ffi = require('ffi')
local t = { n = 0, errs = 0 }
_G.corotest = t
local co = coroutine.create(function() while true do local b = ffi.new('int[4]'); b[0] = 1; t.n = t.n + b[0]; coroutine.yield() end end)
local wr = coroutine.wrap(function() while true do ffi.new('int[4]'); coroutine.yield() end end)
mod.on_frame(function()
  local ok, err = coroutine.resume(co)
  if ok then ok, err = pcall(wr) end
  if not ok then t.errs = t.errs + 1; t.last = tostring(err) end
end)
