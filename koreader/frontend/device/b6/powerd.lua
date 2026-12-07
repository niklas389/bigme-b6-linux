--[[--
Battery (sysfs, fuelgauged) and frontlight (b6light: cold and warm LED channels of the LM3630A).

KOReader's intensity 0..100 is the level of the stronger channel up to 190, the highest value
Bigme's own settings app uses per channel (docs/hardware.md); warmth 0..100 moves light from cold to
warm (0 = cold only, 50 = both at the level, 100 = warm only). Same mapping as ui/light.h. The kernel
driver cannot be read back; b6light keeps the last values in /run/b6light and the last "on" level in
/var/lib/b6light/on. The system owns the light (docs/settings-app.md): the overlay, the Settings app,
a soft key and sleep handling change it too, so KOReader reads the state file again (sync) before it
reports or switches the light, instead of trusting what it set itself.

@module device.b6.powerd
]]

local BasePowerD = require("device/generic/powerd")

local B6LIGHT = os.getenv("B6_LIGHT") or "/usr/local/bin/b6light"
local STATE = os.getenv("B6LIGHT_STATE") or "/run/b6light"
local STATE_ON = os.getenv("B6LIGHT_STATE") and (STATE .. ".on") or "/var/lib/b6light/on"
local BAT = "/sys/class/power_supply/battery/"
local LIGHT_MAX = 190
local DEFAULT_INTENSITY = 20 -- what "light on" restores if the light was off when KOReader started

local B6PowerD = BasePowerD:new{
    fl_min = 0,
    fl_max = 100,
    fl_warmth_min = 0,
    fl_warmth_max = 100,
}

local function round(x) return math.floor(x + 0.5) end

--- Split intensity (0..100) and warmth (0..100) into the two channel values (0..LIGHT_MAX).
function B6PowerD.channels(intensity, warmth)
    local b = round(intensity * LIGHT_MAX / 100)
    local cold = warmth <= 50 and b or round(b * (100 - warmth) * 2 / 100)
    local warm = warmth >= 50 and b or round(b * warmth * 2 / 100)
    return cold, warm
end

--- Inverse of channels(): returns intensity, warmth.
function B6PowerD.fromChannels(cold, warm)
    local b = math.max(cold, warm)
    if b <= 0 then return 0, nil end
    local warmth = cold >= warm and round(warm * 50 / b) or 100 - round(cold * 50 / b)
    return math.min(100, round(b * 100 / LIGHT_MAX)), warmth
end

local function readStatus()
    local f = io.popen(B6LIGHT .. " status 2>/dev/null")
    if not f then return 0, 0 end
    local s = f:read("*a") or ""
    f:close()
    local cold, warm = s:match("cold (%d+) warm (%d+)")
    return tonumber(cold) or 0, tonumber(warm) or 0
end

local function readPair(path)
    local f = io.open(path, "r")
    if not f then return end
    local s = f:read("*l") or ""
    f:close()
    local c, w = s:match("^(%d+) (%d+)")
    return tonumber(c), tonumber(w)
end

function B6PowerD:init()
    local cold, warm = readStatus()
    local intensity, warmth = B6PowerD.fromChannels(cold, warm)
    self.hw_cold, self.hw_warm = cold, warm
    self.hw_intensity = intensity
    self.hw_warmth = warmth or 50
    self.fl_warmth = self.hw_warmth
end

--- Take over a level someone else set (state file differs from what KOReader last applied).
function B6PowerD:sync()
    local cold, warm = readPair(STATE)
    if not cold or (cold == self.hw_cold and warm == self.hw_warm) then return end
    self.hw_cold, self.hw_warm = cold, warm
    local intensity, warmth = B6PowerD.fromChannels(cold, warm)
    if intensity > 0 then
        self.hw_intensity, self.fl_intensity, self.is_fl_on = intensity, intensity, true
        if warmth then self.hw_warmth, self.fl_warmth = warmth, warmth end
    else
        self.hw_intensity, self.is_fl_on = 0, false
        local oc, ow = readPair(STATE_ON)          -- the level "on" restores
        if oc and oc + ow > 0 then
            local oi, owa = B6PowerD.fromChannels(oc, ow)
            self.fl_intensity = oi
            if owa then self.hw_warmth, self.fl_warmth = owa, owa end
        end
    end
end

function B6PowerD:isFrontlightOn()
    self:sync()
    return self.is_fl_on
end

function B6PowerD:frontlightWarmth()
    self:sync()
    return self.fl_warmth
end

function B6PowerD:apply(intensity, warmth)
    local cold, warm = B6PowerD.channels(intensity, warmth)
    os.execute(string.format("%s set %d %d >/dev/null 2>&1", B6LIGHT, cold, warm))
    self.hw_intensity, self.hw_warmth = intensity, warmth
    self.hw_cold, self.hw_warm = cold, warm
end

-- While the light is off, report the intensity "on" should restore (BasePowerD keeps it in
-- fl_intensity and decides on/off with isFrontlightOnHW).
function B6PowerD:frontlightIntensityHW()
    return self.hw_intensity > 0 and self.hw_intensity or DEFAULT_INTENSITY
end
function B6PowerD:frontlightWarmthHW() return self.hw_warmth end
function B6PowerD:isFrontlightOnHW() return self.hw_intensity > 0 end

function B6PowerD:setIntensityHW(intensity)
    self:apply(intensity, self.fl_warmth or self.hw_warmth)
end

function B6PowerD:setWarmthHW(warmth)
    -- the warmth is kept while the light is off, applied with the next intensity
    if self.hw_intensity > 0 then
        self:apply(self.hw_intensity, warmth)
    else
        self.hw_warmth = warmth
    end
end

function B6PowerD:getCapacityHW()
    return self:read_int_file(BAT .. "capacity")
end

function B6PowerD:isChargingHW()
    return self:read_str_file(BAT .. "status") == "Charging"
end

function B6PowerD:isChargedHW()
    return self:read_str_file(BAT .. "status") == "Full"
end

return B6PowerD
