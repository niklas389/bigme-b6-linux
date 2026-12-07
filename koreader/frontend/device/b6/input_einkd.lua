--[[--
Input backend (is_ffi): events from einkd's INPUT messages. einkd grabs the touch screen and the
soft keys and sends the focused app evdev events (touch as MT type B, in surface coordinates).
PREPARE_SLEEP and RESUMED become the fake keys IntoSS (10000) and OutOfSS (10001), handled by
device/b6/device.lua (like the Kindle port, where the system owns the power key).
PROFILE (the user chose a refresh mode in the overlay) becomes the event B6EinkProfile(name),
handled by plugins/b6einkmode.koplugin (per book or app default).

@module device.b6.input_einkd
]]

local ffi = require("ffi")
local C = ffi.C
local util = require("ffi/util")
local einkd = require("device/b6/einkd")

require("ffi/posix_h")
require("ffi/linux_input_h")

local KEY_INTO_SS, KEY_OUT_OF_SS = 10000, 10001

local input = {
    is_ffi = true,
    sleep_serial = nil, -- serial of the PREPARE_SLEEP to answer with SLEEP_READY
}

local function fake_key(code)
    local sec, usec = util.gettime()
    local t = { sec = sec, usec = usec }
    return {
        { type = C.EV_KEY, code = code, value = 1, time = t },
        { type = C.EV_SYN, code = C.SYN_REPORT, value = 0, time = t },
    }
end

function input.open() return true end
function input.close() return true end
function input.closeAll() return true end

--- Translate one einkd message; returns a list of events or nil.
function input.translate(t, msg)
    if t == einkd.INPUT then
        local evs = {}
        local n = msg.input.count
        for i = 0, n - 1 do
            local e = msg.input.ev[i]
            evs[#evs + 1] = {
                type = e.type, code = e.code, value = e.value,
                time = { sec = e.sec, usec = e.usec },
            }
        end
        return #evs > 0 and evs or nil
    elseif t == einkd.PREPARE_SLEEP then
        input.sleep_serial = msg.sleep.serial
        return fake_key(KEY_INTO_SS)
    elseif t == einkd.RESUMED then
        return fake_key(KEY_OUT_OF_SS)
    elseif t == einkd.PROFILE then
        local name = einkd.PROFILES[msg.profile.profile + 1]
        if name then
            local UIManager = require("ui/uimanager")
            local Event = require("ui/event")
            UIManager:nextTick(function() UIManager:broadcastEvent(Event:new("B6EinkProfile", name)) end)
        end
    elseif t == einkd.VISIBLE then
        -- KOReader came to the front (plugins/b6home: a book asked for by the launcher); only once
        -- KOReader's UI runs (VISIBLE also comes right after the connection is set up)
        local UIManager = package.loaded["ui/uimanager"]
        if UIManager then
            local Event = require("ui/event")
            UIManager:nextTick(function() UIManager:broadcastEvent(Event:new("B6Visible")) end)
        end
    end
    return nil -- HIDDEN: einkd redraws from our surface itself
end

--- Poll once. Returns true + events, false + ETIME (timeout or nothing for us), or nil on a
--- lost connection (KOReader then aborts).
function input.waitForEvent(sec, usec)
    local conn = einkd.conn
    if not conn then return false, C.ETIME end
    local timeout_ms = sec and math.floor(sec * 1000 + (usec or 0) / 1000) or -1
    local t, msg = einkd.recv(conn, timeout_ms)
    if t == nil then
        io.stderr:write("input_einkd: ", tostring(msg), "\n")
        return nil
    end
    if t == false then return false, C.ETIME end
    local evs = input.translate(t, msg)
    if evs then return true, evs end
    return false, C.ETIME
end

return input
