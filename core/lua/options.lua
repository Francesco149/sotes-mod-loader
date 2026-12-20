-- core/lua/options.lua — mod.ui.native (api 1.14, embedded): pages of settings inside the game's own Options.
-- Receives (hook, mem, sym, log, ui, edition_fn); sets ui.native.  SE editions (ense-en / ense-jp); enold: off.
--
-- A mod adds an ENTRY to the game's Options list (title Options = opt_list_title; in-game F1 → System → Options =
-- the system menu's case 23).  Choosing it opens a PAGE drawn by retail's own options-page code: the loader drives
-- the Graphics page (opt_page(this, 41) — "Options: Screen Settings") with hooks that swap its title, window height,
-- list capacity and rows for the mod's, so the page frame, cursor, choice pop-ups, help line and the Default
-- Settings / Cancel Changes / Save and Exit buttons are the game's own.
--
-- RE (SE EN; JP the same code at its own VAs, tools/symgen_manual.tsv):
--   settings     *(opt_settings) → {arr, u16 count = 115}: 28-byte records, index = option id: +4 default, +8 applied,
--                +12 edited value; the pages read arr + 28·id + 12 for every row.  Our ids (120..239) lie past the
--                count, so the array is copied once into a 256-record one of our own (retail's own malloc) and the
--                pointer swapped; the count stays 115 so config.dat (and the snapshot / commit loops) never see ours.
--   opt_label / opt_value / opt_choices / opt_help (stdcall, id first): label, value text, the choice list
--                (out[] = values, returns the count), the help line.  opt_set (thiscall settings, id, value) = the
--                pop-up's pick and Default Settings.  opt_commit (fastcall settings) = Save and Exit (+12 → +8).
--   list rows    list +0x174 → hdr {+4 cap, +8 cols, +0xc page, +0x10 count, +0x14 cursor}; +0x17c rows ×16
--                {kind, id, enabled, cells}.  ui_list_add (thiscall list, kind, id) → row | -1 when full.
--   geometry     a list window is 28·rows + 72 high with a title; the Options list (32, 8, 320) holds 7 rows,
--                the Graphics page (160, 16, 456) 7 options + 3 buttons; the help box starts at y 392, so a page
--                takes at most 8 rows (the 8th: window + list lifted 6 px, so it still ends above the help box).  Choice pop-ups open at y 128 (moved up when a long list would not fit).
--   the list loop's `switch (selected id)` has no case for ours, so the pick is turned into retail's 41 (the
--   Graphics page) for one dispatch: the row's id is swapped in the menu runner's post-hook and restored when the
--   page returns.
--
-- API:
--   ui.native.page{ id=, entry=, entry_help=, title=, rows = { row, ... }, on_save=fn, on_cancel=fn } -> page | nil, err
--     row = { label=, labels = {...} (value texts, ≤ 13), default = 1 (1-based; or fn, read when the page opens),
--             get = fn() -> index,
--             set = fn(index), help = str | fn(index), enabled = fn() -> bool, live = bool (set on every pick) }
--     non-live rows are set on Save and Exit (only when changed); live rows on each pick (a preview) and set back to
--     their value at opening when the page is left without saving, then on_cancel.  Back (Esc / C) on a page saves,
--     as retail's own pages do.
--   ui.native.status() -> {armed, why, pages, open, notice}
--
-- Restart notice (2026-12-20, always on): the sounds are registered once at boot, so Sound Settings → Select Combat Voice
-- (option 21: 0 additional, 1 original) changes nothing until the next start, and the game doesn't say so.  While the picked
-- set differs from the LOADED one, its help line and, back in the Options list, Sound Settings' help line say to restart.
local hook, mem, sym, log, ui, edition, game = ...
local ffi = require('ffi')

local ID0, IDMAX = 120, 239          -- our option ids (settings records past retail's 115)
local ENTRY0 = 240                   -- our Options-list entry ids (never index the settings table)
local NREC = 256
local GFX_PAGE = 41                  -- retail's Graphics page (')')
local RETAIL_GFX_ROWS = { [6] = true, [14] = true, [15] = true, [25] = true, [8] = true, [27] = true, [7] = true }
local MAXROWS, MAXCHOICES = 8, 13   -- 7 rows fit retail's page window (y 16) above the help box; an 8th lifts window + list 6 px

local st = { armed = false, why = nil, pages = {}, by_entry = {}, by_id = {}, next_id = ID0,
             opts_list = 0, title_build = false, last_list = 0, pending = nil, active = nil, saved = false }
local function addr(p) if p == nil then return 0 end if type(p) == 'number' then return p end
  return tonumber(ffi.cast('uintptr_t', p)) end
local function logf(...) log('[options] ' .. string.format(...)) end

local SIG = {
  opt_list_title = 'int __thiscall(void*, int)',
  opt_page       = 'int __thiscall(void*, int)',
  ui_win_new     = 'int __thiscall(void*, int, int, int, int, int, int)',
  ui_list_new    = 'int __thiscall(void*, int, int, int, int, int, int)',
  ui_win_list    = 'void* __thiscall(void*, int, int, int, int, int, int, int, int, int*, int*, void*, int)',
  ui_win_title   = 'int __stdcall(int, void*)',
  ui_list_add    = 'int __thiscall(void*, int, int)',
  ui_text_set    = 'int __thiscall(void*, const char*)',
  opt_value      = 'char* __stdcall(short, int, char*)',
  opt_label      = 'char* __stdcall(short, char*)',
  opt_choices    = 'unsigned short __stdcall(short, int*)',
  opt_help       = 'char* __stdcall(short, char*)',
  opt_commit     = 'void __fastcall(void*)',
  opt_choose     = 'int __thiscall(void*, int)',
  opt_set        = 'int __thiscall(void*, unsigned short, int)',
  menu_runner    = 'int __thiscall(void*, void*, int, void*, int, unsigned int)',   -- == title.lua's
}
local C = {}   -- callable retail functions
local function fn(name, sig) local va = sym.va(name); if not va then return nil end
  return ffi.cast(sig:gsub('^(.-)%s*(__%a+)(%b())$', '%1 (%2 *)%3'), va) end

-- ── the settings table ──────────────────────────────────────────────────────────
local function settings_obj() local g = sym.va('opt_settings'); return g and (mem.read_u32(g) or 0) or 0 end
local function rec(id) local o = settings_obj(); if o == 0 then return nil end
  local a = mem.read_u32(o) or 0; return a ~= 0 and (a + 28 * id) or nil end
local function extend()
  local o = settings_obj()
  if o == 0 then return nil, 'no settings object' end
  local a, n = mem.read_u32(o) or 0, mem.read_u16(o + 4) or 0
  if a == 0 or n == 0 or n > ID0 then return nil, 'settings table not as expected (count ' .. n .. ')' end
  if st.arr and a == st.arr then return true end
  local p = C.malloc(28 * NREC)
  local na = addr(p)
  if na == 0 then return nil, 'malloc failed' end
  ffi.fill(p, 28 * NREC, 0)
  ffi.copy(p, ffi.cast('void*', a), 28 * n)
  mem.write_u32(o, na)
  st.arr = na
  logf('settings table %d records @ 0x%x -> 0x%x (room for ids %d..%d)', n, a, na, ID0, IDMAX)
  return true
end
local function rget(id, off) local r = rec(id); return r and mem.read_i32(r + off) or 0 end
local function rset(id, off, v) local r = rec(id); if r then mem.write_u32(r + off, v) end end

-- ── list helpers ────────────────────────────────────────────────────────────────
local function list_hdr(l) return mem.read_u32(l + 0x174) or 0 end
local function list_rows(l) return mem.read_u32(l + 0x17c) or 0 end
local function list_count(l) local h = list_hdr(l); return h ~= 0 and (mem.read_i32(h + 0x10) or 0) or 0 end
local function list_cursor(l) local h = list_hdr(l); return h ~= 0 and (mem.read_i32(h + 0x14) or -1) or -1 end
local function row_id(l, i) return mem.read_i32(list_rows(l) + 16 * i + 4) or 0 end
local function row_kind(l, i) return mem.read_i32(list_rows(l) + 16 * i) or -1 end
local function selected(l) if l == 0 or list_hdr(l) == 0 then return nil end
  local c = list_cursor(l); if c < 0 or c >= list_count(l) then return nil end; return row_id(l, c), c end

local bufs = {}   -- C strings kept alive (labels / titles handed to retail)
local function cstr(s) s = tostring(s or ''); local b = bufs[s]
  if not b then b = ffi.new('char[?]', #s + 1, s); bufs[s] = b end; return b end
local function call_text(v, ...) if type(v) == 'function' then local ok, r = pcall(v, ...); return ok and r or '' end
  return v end
local function nentries() local n = 0; for _ in pairs(st.by_entry) do n = n + 1 end; return n end

local function add_row(list, kind, id, label)
  local r = C.list_add(ffi.cast('void*', list), kind, id)
  if r >= 0 and label then C.list_text(ffi.cast('void*', list), r, 0, cstr(label)) end
  return r
end

-- ── the Options list: our entries right after Graphics Settings (before Sound Settings, 42) ───────────────────────────────────
local function grow_rows() return nentries() end
local function opts_list_sig_ok(list)       -- rows 0, 1 are retail's 40 (Game & Control), 41 (Graphics)
  return list_count(list) >= 2 and row_id(list, 0) == 40 and row_id(list, 1) == 41
end

-- ── a page ──────────────────────────────────────────────────────────────────────
local function row_value(p, r) local ok, v = pcall(r.get); v = ok and tonumber(v) or r.default or 1
  if v < 1 or v > #r.labels then v = r.default or 1 end; return v - 1 end
local function page_open(p)
  st.saved = false
  for _, r in ipairs(p.rows) do
    local v = row_value(p, r)
    r.orig = v
    local d = r.default
    if type(d) == 'function' then local ok, x = pcall(d); d = ok and tonumber(x) or 1 end
    rset(r.id, 4, (d or 1) - 1); rset(r.id, 8, v); rset(r.id, 12, v)
  end
end
local function resync_live(p)
  for _, r in ipairs(p.rows) do if r.live then local v = row_value(p, r); rset(r.id, 8, v); rset(r.id, 12, v) end end
end
local function refresh_enabled(p)
  local l = p.list
  if not l or l == 0 then return end
  for i = 0, list_count(l) - 1 do
    local r = st.by_id[row_id(l, i)]
    if r and row_kind(l, i) == 0 and r.enabled then
      local ok, e = pcall(r.enabled)
      mem.write_u32(list_rows(l) + 16 * i + 8, (ok and e == false) and 0 or 1)
    end
  end
end

-- ── the restart notice ──────────────────────────────────────────────────────────
local SOUND_PAGE, OPT_COMBAT_VOICE = 42, 21
local NOTICE = {   -- ense-jp: Shift-JIS
  ['ense-en'] = { row = 'Restart the game to use this voice-set in combat.',
                  list = 'Restart the game to use the combat voices you selected.' },
  ['ense-jp'] = { row = '\137\185\144\186\130\204\149\207\141\088\130\205\129\065\131\081\129\091\131\128\130\240\141\196\139\078\147\174\130\183\130\233\130\198\148\189\137\102\130\179\130\234\130\220\130\183\129\066',     -- 音声の変更は、ゲームを再起動すると反映されます。
                  list = '\144\237\147\172\137\185\144\186\130\204\149\207\141\088\130\240\148\189\137\102\130\183\130\233\130\201\130\205\129\065\131\081\129\091\131\128\130\240\141\196\139\078\147\174\130\181\130\196\130\173\130\190\130\179\130\162\129\066' }, -- 戦闘音声の変更を反映するには、ゲームを再起動してください。
}
-- the set in field `off` isn't the one the game loaded at boot.  On the page = +12, the edited value; in the list = +8, the
-- applied one: +12 is only filled from the config when a page opens (it holds the default until then).
local function voice_pending(off)
  local ok, v = pcall(function() return game.voice.status() end)
  if not ok or not v or (v.bank or 0) == 0 or (v.deluxe or 0) == 0 or not rec(OPT_COMBAT_VOICE) then return false end
  return (rget(OPT_COMBAT_VOICE, off) == 0) ~= ((v.deluxe_ok or 0) > 0)
end
local function notice(where)
  local t = NOTICE[edition()]
  st.notice = t and voice_pending(where == 'row' and 12 or 8) and where or nil
  return st.notice and t[where]
end

-- ── hooks ───────────────────────────────────────────────────────────────────────
local H = {}
function H.list_title_pre() st.title_build = true end
function H.list_title_post() st.title_build = false end

function H.win_new_pre(ctx)
  local a = ctx.args
  if st.title_build and a[2] == 32 and a[3] == 8 and a[4] == 320 and a[5] == 268 then
    a[5] = 268 + 28 * grow_rows()
  elseif st.active and st.active.building and a[2] == 160 and a[3] == 16 and a[4] == 456 then
    a[5] = 28 * (#st.active.rows + 3) + 72
    ctx.page_win = true
  end
end
function H.win_new_post(ctx)                 -- the page's window object: its open animation (status().ready)
  if ctx.page_win and st.active then st.active.win = addr(ctx.ret) end
end
function H.list_new_pre(ctx)
  local a = ctx.args
  if st.title_build and a[2] == 40 and a[4] == 7 and a[5] == 1 then
    a[4] = 7 + grow_rows(); a[6] = a[4]
  elseif st.active and st.active.building and a[2] == 40 and a[4] == 10 and a[5] == 2 then
    a[4] = #st.active.rows + 3; a[6] = a[4]
  end
end
function H.list_new_post(ctx)
  local a = ctx.args
  if st.title_build and a[2] == 40 and a[5] == 1 then st.opts_list = addr(ctx.ret); st.title_build = false
  elseif st.active and st.active.building and a[2] == 40 and a[5] == 2 then
    st.active.list = addr(ctx.ret); st.active.building = false
  end
end
local function title_ptr() return sym.va('opt_title_str') end
function H.win_list_pre(ctx)
  local a = ctx.args
  if addr(a[12]) == title_ptr() and a[3] == 32 and a[5] == 320 and a[8] == 7 then   -- the in-game Options list
    a[8] = 7 + grow_rows(); ctx.opts = true
  elseif st.popup_for then                                                          -- our choice pop-up
    local h = 28 * a[8] + 72
    if a[4] + h > 464 then a[4] = math.max(8, 464 - h) end
    st.popup_rect = { x = a[3], y = a[4], w = a[5], h = h }   -- status().popup_rect (640 x 480 UI coordinates)
    st.popup_for = nil
    ctx.popup = true
  end
end
function H.win_list_post(ctx)
  if ctx.opts then st.opts_list = mem.read_u32(addr(ctx.args[11])) or 0 end
  if ctx.popup then st.popup_list = mem.read_u32(addr(ctx.args[11])) or 0 end
end
function H.win_title_pre(ctx)
  local p = st.active
  if p and p.building then ctx.args[2] = cstr(p.title) end
end

function H.list_add_pre(ctx)
  local a = ctx.args
  local l = addr(a[1])
  if l ~= 0 and l == st.opts_list and a[2] == 0 and a[3] == 42 and opts_list_sig_ok(l) then   -- after Graphics
    for _, p in ipairs(st.pages) do p.entry_row = add_row(l, 0, p.entry_id, p.entry) end
  elseif st.active and l == st.active.list and a[2] == 0 and RETAIL_GFX_ROWS[a[3]] then
    local p = st.active
    if not p.rows_added then
      p.rows_added = true
      for _, r in ipairs(p.rows) do add_row(l, 0, r.id, r.label) end
      refresh_enabled(p)
    end
    ctx.blocked, ctx.ret = true, -1          -- the retail row's label call that follows is a no-op for row -1
  end
end

function H.text_set_pre(ctx)                 -- the Options list's help line for our entries
  if st.last_list == 0 or st.last_list ~= st.opts_list then return end
  local id = selected(st.opts_list)
  local p = id and st.by_entry[id]
  if p then ctx.args[2] = cstr(call_text(p.entry_help) or ''); return end
  local n = id == SOUND_PAGE and notice('list')
  if n then ctx.args[2] = cstr(n) end
end

function H.runner_pre(ctx) st.last_list = addr(ctx.args[2]) end
function H.runner_post(ctx)
  local l = addr(ctx.args[2])
  if ctx.ret ~= 12 or l == 0 or l ~= st.opts_list then return end
  local id, c = selected(l)
  local p = id and st.by_entry[id]
  if not p then return end
  mem.write_u32(list_rows(l) + 16 * c + 4, GFX_PAGE)   -- one dispatch as retail's Graphics page
  st.pending = { page = p, list = l, row = c }
end

function H.page_pre(ctx)
  ctx.sound = ctx.args[2] == SOUND_PAGE
  local pd = st.pending
  if not (pd and ctx.args[2] == GFX_PAGE) then return end
  st.pending = nil
  local ok, err = extend()
  if not ok then logf('page %s not opened: %s', pd.page.id, err)
    mem.write_u32(list_rows(pd.list) + 16 * pd.row + 4, pd.page.entry_id); ctx.blocked, ctx.ret = true, 0; return end
  local p = pd.page
  p.building, p.rows_added, p.list, p.restore = true, false, 0, pd
  page_open(p)
  st.active = p
  ctx.ours = true
end
function H.page_post(ctx)
  if ctx.sound then st.last_list = st.opts_list end   -- as below: the list's help line comes before its next runner frame
  if not ctx.ours then return end
  local p = st.active
  st.active = nil
  st.last_list = st.opts_list            -- the list loop sets its help line before its next runner frame
  if p then
    p.building = false
    local pd = p.restore
    if pd then mem.write_u32(list_rows(pd.list) + 16 * pd.row + 4, p.entry_id) end
    if not st.saved then                 -- left without saving: live rows go back to where the page found them
      for _, r in ipairs(p.rows) do
        if r.live and row_value(p, r) ~= r.orig then
          local ok, e = pcall(r.set, r.orig + 1); if not ok then logf('%s set: %s', r.label, e) end
        end
      end
      if p.on_cancel then local ok, e = pcall(p.on_cancel); if not ok then logf('%s on_cancel: %s', p.id, e) end end
    end
  end
end

local function ours(id) return st.by_id[id] end
function H.value_pre(ctx)
  local r = ours(ctx.args[1]); if not r then return end
  local v = tonumber(ctx.args[2]) or 0
  local t = r.labels[v + 1] or '?'
  ffi.copy(ctx.args[3], t)
  ctx.blocked, ctx.ret = true, ctx.args[3]
end
function H.label_pre(ctx)
  local r = ours(ctx.args[1]); if not r then return end
  ffi.copy(ctx.args[2], r.label); ctx.blocked, ctx.ret = true, ctx.args[2]
  st.popup_for = r                                      -- the pop-up's window is made right after its label
  st.popup_row, st.popup_list = r, nil
end
function H.choices_pre(ctx)
  local r = ours(ctx.args[1]); if not r then return end
  local out = ctx.args[2]
  for i = 0, #r.labels - 1 do out[i] = i end
  ctx.blocked, ctx.ret = true, #r.labels
end
function H.help_pre(ctx)
  if ctx.args[1] == OPT_COMBAT_VOICE then
    local n = notice('row')
    if n then ffi.copy(ctx.args[2], n); ctx.blocked, ctx.ret = true, ctx.args[2] end
    return
  end
  local r = ours(ctx.args[1]); if not r then return end
  local h = call_text(r.help, rget(r.id, 12) + 1) or ''
  ffi.copy(ctx.args[2], h); ctx.blocked, ctx.ret = true, ctx.args[2]
end
function H.set_post(ctx)
  local r = ours(ctx.args[2]); if not r then return end
  local p = st.active
  if r.live then
    local ok, e = pcall(r.set, (tonumber(ctx.args[3]) or 0) + 1)
    if not ok then logf('%s set: %s', r.label, e) end
    if p then resync_live(p) end
  end
  if p then refresh_enabled(p) end
end
function H.commit_pre()
  local p = st.active; if not p then return end
  for _, r in ipairs(p.rows) do
    local v = rget(r.id, 12)
    if not r.live and v ~= r.orig then
      local ok, e = pcall(r.set, v + 1)
      if not ok then logf('%s set: %s', r.label, e) end
    end
  end
  st.saved = true
  if p.on_save then local ok, e = pcall(p.on_save); if not ok then logf('%s on_save: %s', p.id, e) end end
end

local function install()
  if st.armed then return true end
  if st.why then return nil, st.why end
  local ed = edition()
  if ed ~= 'ense-en' and ed ~= 'ense-jp' then st.why = 'Options pages: SE editions only (this is ' .. tostring(ed) .. ')'; return nil, st.why end
  local need = { 'opt_list_title', 'opt_page', 'ui_win_new', 'ui_list_new', 'ui_win_list', 'ui_win_title', 'ui_list_add',
                 'ui_list_text', 'ui_text_set', 'opt_value', 'opt_label', 'opt_choices', 'opt_help', 'opt_commit',
                 'opt_set', 'menu_runner', 'opt_settings', 'opt_title_str', 'crt_malloc' }
  for _, n in ipairs(need) do if not sym.va(n) then st.why = 'symbol missing: ' .. n; return nil, st.why end end
  C.list_add = fn('ui_list_add', SIG.ui_list_add)
  C.list_text = fn('ui_list_text', 'void __thiscall(void*, int, int, const char*)')
  C.malloc = ffi.cast('void* (__cdecl *)(unsigned int)', sym.va('crt_malloc'))
  local function T(name, spec) hook.typed(sym.va(name), SIG[name], spec) end
  T('opt_list_title', { pre = H.list_title_pre, post = H.list_title_post })
  T('ui_win_new', { pre = H.win_new_pre, post = H.win_new_post })
  T('ui_list_new', { pre = H.list_new_pre, post = H.list_new_post })
  T('ui_win_list', { pre = H.win_list_pre, post = H.win_list_post })
  T('ui_win_title', { pre = H.win_title_pre })
  T('ui_list_add', { pre = H.list_add_pre })
  T('ui_text_set', { pre = H.text_set_pre })
  T('menu_runner', { pre = H.runner_pre, post = H.runner_post })
  T('opt_page', { pre = H.page_pre, post = H.page_post })
  T('opt_value', { pre = H.value_pre })
  T('opt_label', { pre = H.label_pre })
  T('opt_choices', { pre = H.choices_pre })
  T('opt_help', { pre = H.help_pre })
  T('opt_set', { post = H.set_post })
  T('opt_commit', { pre = H.commit_pre })
  if sym.va('opt_choose') then   -- status().popup: a row's choice list is up (a mod drawing on the page hides then)
    T('opt_choose', { pre = function() st.choosing = true end, post = function() st.choosing = false end })
  end
  st.armed = true
  logf('armed on %s (Options list + page hooks)', ed)
  return true
end

local native = {}
function native.page(spec)
  if type(spec) ~= 'table' or type(spec.rows) ~= 'table' then error('ui.native.page{entry=, rows={...}}', 2) end
  if #spec.rows < 1 or #spec.rows > MAXROWS then return nil, 'a page takes 1..' .. MAXROWS .. ' rows' end
  local ok, err = install()
  if not ok then return nil, err end
  local p = { id = spec.id or spec.entry, entry = spec.entry or spec.title or 'Mod Settings', entry_help = spec.entry_help or '',
              title = spec.title or ('Options: ' .. (spec.entry or 'Mod Settings')), on_save = spec.on_save,
              on_cancel = spec.on_cancel, rows = {} }
  p.entry_id = ENTRY0 + #st.pages
  if p.entry_id > 254 then return nil, 'too many pages' end
  for _, r in ipairs(spec.rows) do
    if type(r.labels) ~= 'table' or #r.labels < 1 or #r.labels > MAXCHOICES then
      return nil, ('row %s: 1..%d labels'):format(tostring(r.label), MAXCHOICES) end
    if type(r.get) ~= 'function' or type(r.set) ~= 'function' then return nil, 'row ' .. tostring(r.label) .. ': get / set' end
    if st.next_id > IDMAX then return nil, 'out of option ids' end
    local row = { id = st.next_id, label = r.label or '?', labels = r.labels, default = r.default or 1, get = r.get,
                  set = r.set, help = r.help, enabled = r.enabled, live = r.live and true or false }
    st.next_id = st.next_id + 1
    st.by_id[row.id] = row
    p.rows[#p.rows + 1] = row
  end
  st.pages[#st.pages + 1] = p
  st.by_entry[p.entry_id] = p
  logf('page "%s": %d rows (ids %d..%d), entry %d', p.entry, #p.rows, p.rows[1].id, p.rows[#p.rows].id, p.entry_id)
  return p
end
-- status().cursor = the highlighted row {kind, id} of the open page (else of the Options list): retail's buttons are
-- kind 3 ids 36 Default Settings, 37 Cancel Changes, 35 Save and Exit; rows kind 0 with the page's ids (row.id)
function native.status()
  local open = st.active and st.active.id or nil
  local l = st.active and st.active.list or st.opts_list
  local cur
  if l and l ~= 0 and list_hdr(l) ~= 0 then
    local c = list_cursor(l)
    if c >= 0 and c < list_count(l) then cur = { kind = row_kind(l, c), id = row_id(l, c) } end
  end
  -- ready: the page window finished opening — retail draws a window's contents once its open progress (+0x54,
  -- 0..1000) reaches 1000 or it opens at once (+0x58) (window draw SE 0x5e5e00); a page that is still growing = false
  local pc                                   -- the highlighted choice of the open list (1-based = the row's labels)
  if st.choosing == true and st.popup_list and st.popup_list ~= 0 and list_hdr(st.popup_list) ~= 0 then
    local c = list_cursor(st.popup_list)
    if c >= 0 and c < list_count(st.popup_list) then pc = c + 1 end
  end
  local ready
  if open then
    local w = st.active.win
    ready = w ~= nil and w ~= 0 and ((mem.read_i32(w + 0x54) or 0) >= 1000 or (mem.read_i32(w + 0x58) or 0) ~= 0)
  end
  return { armed = st.armed, why = st.why, pages = #st.pages, open = open, settings = st.arr, cursor = cur,
           popup = st.choosing == true, popup_rect = st.choosing == true and st.popup_rect or nil, ready = ready,
           popup_row = st.choosing == true and st.popup_row and st.popup_row.label or nil, popup_cursor = pc,
           notice = st.notice }
end
ui.native = native
return install
