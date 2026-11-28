-- tests/mods/optdemo — mod.ui.native under test.  _G.optdemo = the values / event log the test reads.
local native = mod.ui.native
local t = { a = 1, b = 2, live = 1, long = 1, saves = 0, cancels = 0, log = {} }
_G.optdemo = t
local function ev(s) t.log[#t.log + 1] = s end
local COLORS = { "Original", "Red", "Orange", "Yellow", "Green", "Teal", "Sky", "Blue", "Navy", "Purple", "Pink",
                 "White", "Black" }
t.page = native.page{
  id = "optdemo", entry = "Test Page", title = "Options: Test Page", entry_help = "The loader's test page.",
  rows = {
    { label = "Staged Row", labels = { "Alpha", "Beta", "Gamma" }, default = 3, get = function() return t.a end,
      set = function(i) t.a = i; ev("a=" .. i) end, help = "Applied on Save and Exit." },
    { label = "Second Row", labels = { "On", "Off" }, default = 1, get = function() return t.b end,
      set = function(i) t.b = i; ev("b=" .. i) end, help = function(i) return "Currently " .. i .. "." end },
    { label = "Live Row", labels = { "One", "Two", "Three" }, live = true, get = function() return t.live end,
      set = function(i) t.live = i; ev("live=" .. i) end, help = "Set on every pick." },
    { label = "Long List", labels = COLORS, get = function() return t.long end,
      set = function(i) t.long = i; ev("long=" .. i) end, help = "13 choices." },
    { label = "Greyed Row", labels = { "n/a" }, get = function() return 1 end, set = function() end,
      enabled = function() return t.live == 2 end, help = "Enabled while Live Row is Two." },
  },
  on_save = function() t.saves = t.saves + 1; ev("save") end,
  on_cancel = function() t.cancels = t.cancels + 1; ev("cancel") end,
}
