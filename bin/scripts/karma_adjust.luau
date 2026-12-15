-- karma_adjust.luau  --  Karma menu for the character you are playing.
-- Menu: F4 (or Insert) -> Extensions -> "Karma". Needs karma_control.asi in bin\plugins.
--
-- One short page (layout in the Menu section below).
--
-- How it works (MODLOG.md):
--   * Karma score: one number per character, game limits -100 .. +10 (measured).
--   * Tier comes from the score alone. Borders measured with the game's level function:
--       above -11 level 7, -41 < x <= -11 level 5, -71 < x <= -41 level 4, x <= -71 level 2.
--     Tier names are the game's own (english text: Professional 04, Hardened 03, Violent 02,
--     Psycho 01, then Irredeemable); their order against the four levels is inferred.
--   * Below the score is the "condition" (0..3). Here: Irredeemable warnings. 3 = Irredeemable:
--     the game ignores every karma change while it is 3 (read from code), so raise/lower do
--     nothing until warnings are set back to none. The setter is a plain store (measured both ways).
--   * Score changes go through the game's own karma function via the plugin (marked setter
--     call, value + 1000), so the HUD follows like for a real event.
--   * Game karma mode goes to the plugin as a marked setter call (5000 + mode); the plugin
--     writes karma.ini: Normal x1/x1, Halted x0/x0, Psycho: losses x-1 (a crime raises karma
--     by what it would have cost), gains x1; Inverted: losses x-1, gains x-1.

local MenuBridge = require("menu_bridge")

local N_ID = "PLAYER::_GET_CURRENT_PLAYER_ID"
local N_CHAR = "PLAYER::_GET_PLAYER_CHARACTER_HASH"
local N_GET = "PLAYER::_GET_STORY_CHARACTER_TEMPERAMENT_VALUE"
local N_COND = "PLAYER::_GET_STORY_CHARACTER_TEMPERAMENT_CONDITION"
local N_SET = "PLAYER::_SET_STORY_CHARACTER_TEMPERAMENT_VALUE"
local N_SET_COND = "PLAYER::_SET_STORY_CHARACTER_TEMPERAMENT_CONDITION"

local KARMA_MIN, KARMA_MAX = -100.0, 10.0 -- measured game clamp
local MARKER = 1000.0
local MODE_BASE = 5000.0
local METER_CELLS = 24

-- Tiers, worst to best. `top` = highest score still in this tier (measured borders).
local TIERS = {
    { name = "Psycho", top = -71, jump = -85 },
    { name = "Violent", top = -41, jump = -55 },
    { name = "Hardened", top = -11, jump = -25 },
    { name = "Professional", top = KARMA_MAX, jump = 0 },
}

local MODES = { "normal", "halted", "psycho", "inverted" }
local MODE_LABEL = {
    normal = "Normal",
    halted = "Halted (nothing counts)",
    psycho = "Psycho (crimes raise karma)",
    inverted = "Inverted (crimes raise, good deeds lower)",
}
local MODE_CODE = { halted = 0, normal = 1, psycho = 2, inverted = 3 }

local function log(msg: string)
    vise.log("[karma-adjust] " .. msg)
end

local function call(name: string, sig: string, ...: any): any
    local ok, result = pcall(vise.native.call, name, sig, ...)
    if ok then
        return result
    end
    return nil
end

local function char_name(h: any): string
    if h == 0x072B3FF4 then
        return "Jason"
    elseif h == 0xD058819F then
        return "Lucia"
    end
    return "Character"
end

local function tier_index(v: number): number
    for i, t in TIERS do
        if v <= t.top then
            return i
        end
    end
    return #TIERS
end

-- ---------------------------------------------------------------------------
-- State
-- ---------------------------------------------------------------------------
local cur_id: number? = nil
local cur_name = "?"
local original: { [number]: number } = {} -- score when the character was first seen this launch
local lock_on: boolean = vise.storage.get("lock_on") == true
local lock_values: { [string]: number } = (function()
    local v = vise.storage.get("lock_values")
    return if type(v) == "table" then v else {}
end)()

local game_mode: string = (function()
    local m = vise.storage.get("game_mode")
    if type(m) == "string" and MODE_LABEL[m] then
        return m
    end
    -- older test versions stored a halt on/off switch; a fresh install starts at Normal (vanilla)
    return if vise.storage.get("halt_on") == true then "halted" else "normal"
end)()
local mode_dirty = true -- push the mode to the plugin once at startup

local pending_delta = 0.0
local pending_target: number? = nil
local pending_cond: number? = nil

local function key_of(id: number): string
    return string.format("%08X", id)
end

-- ---------------------------------------------------------------------------
-- Menu: one short page.
--   Lucia: HARDENED (score -25)              status (press does nothing)
--   Bad [------|------|---O--|---] Good      meter: | = tier borders, O = you
--   Mode: Normal  (press to change)
--   Step size: 10  (press to change)
--   Raise karma (+10) / Lower karma (-10)
--   Jump to: Hardened  (press to pick)  ->  Go to Hardened (score -25)
--   Lock karma where it is                   toggle
--   Irredeemable: none  (press to change)    applies at once
-- ---------------------------------------------------------------------------
local STEPS = { 1, 5, 10, 25 }
local step_size: number = (function()
    local v = vise.storage.get("step_size")
    return if type(v) == "number" and table.find(STEPS, v) then v else 10
end)()

local JUMPS: { { name: string, value: number? } } = {
    { name = "Professional", value = 0 },
    { name = "Hardened", value = -25 },
    { name = "Violent", value = -55 },
    { name = "Psycho", value = -85 },
    { name = "Best possible", value = KARMA_MAX },
    { name = "Worst possible", value = KARMA_MIN },
    { name = "Score at load", value = nil }, -- filled from `original`
}
local jump_i = 1

local IRR_LABEL = { [0] = "none", [1] = "1st warning", [2] = "2nd warning", [3] = "IRREDEEMABLE" }
local pending_cond_next = false

local bridge = MenuBridge.new()
local page = bridge:add_menu("karma_adjust", "Karma", "See and change karma for the character you play")

local function mode_label(): string
    return "Mode: " .. MODE_LABEL[game_mode] .. "  (press to change)"
end
local function step_label(): string
    return string.format("Step size: %d  (press to change)", step_size)
end
local function jump_value(j): number?
    if j.value ~= nil then
        return j.value
    end
    return if cur_id then original[cur_id] else nil
end
local function jump_go_label(): string
    local j = JUMPS[jump_i]
    local v = jump_value(j)
    return if v ~= nil then string.format("Go to %s (score %d)", j.name, math.floor(v + 0.5)) else "Go to " .. j.name
end

page:add_action("status", "Karma: (load into the game)", "Your tier and score", function() end)
page:add_action("meter", "Bad [ ] Good", "| = tier border, O = you", function() end)
page:add_action("mode", mode_label(),
    "Normal: vanilla. Halted: nothing changes karma. Psycho: crimes raise karma. Inverted: crimes raise, good deeds lower.",
    function()
        local i = table.find(MODES, game_mode) or 1
        game_mode = MODES[i % #MODES + 1]
        vise.storage.set("game_mode", game_mode)
        log("mode -> " .. game_mode)
        page:set_label("mode", mode_label())
        mode_dirty = true
    end)
page:add_action("step", step_label(), "How much Raise and Lower change karma", function()
    local i = table.find(STEPS, step_size) or 1
    step_size = STEPS[i % #STEPS + 1]
    vise.storage.set("step_size", step_size)
    page:set_label("step", step_label())
    page:set_label("raise", string.format("Raise karma (+%d)", step_size))
    page:set_label("lower", string.format("Lower karma (-%d)", step_size))
end)
page:add_action("raise", string.format("Raise karma (+%d)", step_size), "Better karma", function()
    log(string.format("click +%d", step_size))
    pending_delta += step_size
end)
page:add_action("lower", string.format("Lower karma (-%d)", step_size), "Worse karma", function()
    log(string.format("click -%d", step_size))
    pending_delta -= step_size
end)
page:add_action("jump_pick", "Jump to: " .. JUMPS[jump_i].name .. "  (press to pick)", "Pick a target, then press Go", function()
    jump_i = jump_i % #JUMPS + 1
    page:set_label("jump_pick", "Jump to: " .. JUMPS[jump_i].name .. "  (press to pick)")
    page:set_label("jump_go", jump_go_label())
end)
page:add_action("jump_go", jump_go_label(), "Sets karma to the picked target", function()
    local v = jump_value(JUMPS[jump_i])
    log("click go " .. JUMPS[jump_i].name .. " -> " .. tostring(v))
    if v ~= nil then
        pending_target = v
        pending_delta = 0
    end
end)

local function set_lock(on: boolean) -- natives: call on the script tick only
    lock_on = on
    log("lock " .. (if on then "on" else "off"))
    if on and cur_id then
        local v = call(N_GET, "u32->f32", cur_id)
        if type(v) == "number" then
            lock_values[key_of(cur_id)] = v
        end
    end
    vise.storage.set("lock_on", lock_on)
    vise.storage.set("lock_values", lock_values)
end
page:add_toggle("lock", "Lock karma where it is", "Keeps the score fixed while on", lock_on, set_lock)
page:add_action("irr", "Irredeemable: -  (press to change)",
    "Hidden scale below the lowest tier: none, 1st warning, 2nd warning, IRREDEEMABLE (karma frozen). Applies at once.",
    function()
        log("click irredeemable next")
        pending_cond_next = true
    end)
bridge:sync(true)
log("loaded. Menu: F4 -> Extensions -> Karma")

-- ---------------------------------------------------------------------------
-- Display helpers
-- ---------------------------------------------------------------------------
local function cell_of(x: number): number
    local frac = math.clamp((x - KARMA_MIN) / (KARMA_MAX - KARMA_MIN), 0, 1)
    return math.clamp(math.floor(frac * METER_CELLS) + 1, 1, METER_CELLS)
end

local function meter(v: number): string
    local cells = table.create(METER_CELLS, "-")
    for i = 1, #TIERS - 1 do
        cells[cell_of(TIERS[i].top)] = "|"
    end
    cells[cell_of(v)] = "O"
    return "Bad [" .. table.concat(cells) .. "] Good"
end

-- ---------------------------------------------------------------------------
-- Changes through the plugin (game's own karma path)
-- ---------------------------------------------------------------------------
local function request(id: number, new_value: number, why: string)
    local before = call(N_GET, "u32->f32", id)
    if type(before) ~= "number" then
        log("no karma record for " .. cur_name .. ", nothing changed")
        return
    end
    local v = math.clamp(new_value, KARMA_MIN, KARMA_MAX)
    if math.abs(v - before) < 0.001 then
        log(string.format("%s already at %.2f (game limits %d .. %+d), nothing to change", cur_name, before, KARMA_MIN, KARMA_MAX))
        return
    end
    call(N_SET, "u32,f32->", id, v + MARKER)
    local after = call(N_GET, "u32->f32", id)
    if type(after) == "number" and (after > KARMA_MAX + 1 or after < KARMA_MIN - 1) then
        call(N_SET, "u32,f32->", id, before)
        log("!! karma_control.asi did not handle the change; put karma back to " .. string.format("%.2f", before))
        return
    end
    local shown = if type(after) == "number" then string.format("%.2f", after) else "?"
    log(string.format("%s (%s): karma %.2f -> %s (asked %.2f)", cur_name, why, before, shown, v))
end

local function send_mode(id: number)
    local before = call(N_GET, "u32->f32", id)
    call(N_SET, "u32,f32->", id, MODE_BASE + MODE_CODE[game_mode])
    local after = call(N_GET, "u32->f32", id)
    if type(after) == "number" and after > KARMA_MAX + 1 then
        call(N_SET, "u32,f32->", id, before) -- plugin did not take it: undo the raw store
        log("!! karma_control.asi did not take the mode switch")
    else
        log("mode sent: " .. game_mode)
    end
end

-- ---------------------------------------------------------------------------
-- Tick
-- ---------------------------------------------------------------------------
local last_seq: number? = nil
local shown: { [string]: string } = {}
local since_sync, since_lock = 0.0, 0.0

local function show(item: string, text: string)
    if shown[item] ~= text then
        shown[item] = text
        page:set_label(item, text)
    end
end

vise.on_tick(function(dt: number)
    since_sync += dt
    since_lock += dt

    -- Menu presses. vise-menu numbers commands from 1 on every launch, but the previous
    -- launch's last command stays in custom_menu_cmd.json; menu_bridge only takes higher
    -- numbers, so it dropped presses after a restart (measured: 1 of 37 ran). Here the
    -- command waiting at startup is skipped and any new number counts.
    local raw = vise.menu.poll_cmd()
    if type(raw) == "string" and #raw > 0 then
        local cmd = MenuBridge.parse_command(raw)
        if cmd ~= nil then
            if last_seq == nil then
                last_seq = cmd.seq
            elseif cmd.seq ~= last_seq then
                last_seq = cmd.seq
                bridge._last_seq = cmd.seq - 1
                bridge:dispatch_command_json(raw) -- callbacks run here, on the script tick
            end
        end
    elseif last_seq == nil then
        last_seq = -1
    end

    local id = call(N_ID, "->u32")
    if type(id) ~= "number" or id == 0 then
        if pending_delta ~= 0 or pending_target ~= nil or pending_cond ~= nil or pending_cond_next then
            log("!! no player id (" .. tostring(id) .. "), change dropped")
        end
        pending_delta, pending_target, pending_cond, pending_cond_next = 0, nil, nil, false
    else
        if id ~= cur_id then
            cur_id = id
            cur_name = char_name(call(N_CHAR, "i32->u32", 0))
        end
        if mode_dirty then
            send_mode(id)
            mode_dirty = false
        end

        local v = call(N_GET, "u32->f32", id)
        if type(v) == "number" then
            if original[id] == nil then
                original[id] = v
                log(string.format("%s score at load: %.2f", cur_name, v))
            end

            if pending_cond_next then
                local c = call(N_COND, "u32->i32", id)
                pending_cond = if type(c) == "number" then (c + 1) % 4 else 0
                pending_cond_next = false
            end
            if pending_cond ~= nil then
                local before = call(N_COND, "u32->i32", id)
                call(N_SET_COND, "u32,i32->", id, pending_cond)
                local after = call(N_COND, "u32->i32", id)
                log(string.format("%s warnings %s -> %s (asked %d)", cur_name, tostring(before), tostring(after), pending_cond))
                pending_cond = nil
            end

            if pending_target ~= nil then
                request(id, pending_target, "set")
                if lock_on then
                    lock_values[key_of(id)] = math.clamp(pending_target, KARMA_MIN, KARMA_MAX)
                    vise.storage.set("lock_values", lock_values)
                end
            elseif pending_delta ~= 0 then
                local t = v + pending_delta
                request(id, t, string.format("%+g", pending_delta))
                if lock_on then
                    lock_values[key_of(id)] = math.clamp(t, KARMA_MIN, KARMA_MAX)
                    vise.storage.set("lock_values", lock_values)
                end
            elseif lock_on and since_lock >= 1.0 then
                since_lock = 0
                local lv = lock_values[key_of(id)]
                if lv == nil then
                    lock_values[key_of(id)] = v
                    vise.storage.set("lock_values", lock_values)
                elseif math.abs(lv - v) > 0.01 then
                    request(id, lv, "lock")
                end
            end
            pending_delta, pending_target = 0, nil

            v = call(N_GET, "u32->f32", id) or v
            local cond = call(N_COND, "u32->i32", id)
            local tier = if cond == 3 then "IRREDEEMABLE" else string.upper(TIERS[tier_index(v)].name)
            show("status", string.format("%s: %s (score %d)%s", cur_name, tier, math.floor(v + 0.5),
                if lock_on then "  LOCKED" else ""))
            show("meter", meter(v))
            show("irr", "Irredeemable: " .. (IRR_LABEL[cond] or tostring(cond)) .. "  (press to change)")
            show("jump_go", jump_go_label())
        end
    end

    if since_sync >= 0.25 and bridge:is_dirty() then
        bridge:sync()
        since_sync = 0
    end
end)
