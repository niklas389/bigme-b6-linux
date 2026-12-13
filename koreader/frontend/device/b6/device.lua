--[[--
Bigme B6 (MT6765, 6" 1072x1448 300 dpi e-ink, Alpine Linux) as an einkd client.
bigme-b6-linux: docs/user-environment.md "KOReader".

The system owns power, sleep, WiFi and the frontlight state across sleep (b6-power-key,
b6-suspend). Before the device sleeps einkd sends PREPARE_SLEEP: KOReader shows its sleep screen,
then answers SLEEP_READY; after the wake RESUMED closes it. KOReader never suspends by itself.

@module device.b6.device
]]

local Generic = require("device/generic/device")
local einkd = require("device/b6/einkd")
local logger = require("logger")

local function yes() return true end
local function no() return false end

local B6 = Generic:extend{
    model = "Bigme B6",
    isTouchDevice = yes,
    hasMultitouch = yes,
    hasKeys = yes,
    hasFewKeys = yes,
    hasFrontlight = yes,
    hasNaturalLight = yes,
    canTurnFrontlightOff = yes,
    hasEinkScreen = yes,
    canHWInvert = no,
    display_dpi = 300,
    isAlwaysFullscreen = yes,
    -- the system decides about sleep, WiFi, power off and reboot
    canSuspend = no,
    canStandby = no,
    canPowerOff = no,
    canReboot = no,
    canRestart = yes,
    hasWifiToggle = no,
    hasWifiManager = no,
    needsScreenRefreshAfterResume = no,
    home_dir = os.getenv("B6_BOOKS") or "/root/Books",
}

-- Soft keys below the panel (fts_ts_b6, docs/hardware.md). einkd maps them to their configured
-- actions (/etc/b6-keys.conf, docs/user-environment.md) and sends KOReader only these: Menu, Back,
-- Home (only while no launcher runs), page down/up ("next"/"prev"), and B6Key1..5 for a key set to
-- "ko:ACTION" (KEY_MACRO1 + N - 1; plugins/b6keys runs the dispatcher action).
B6.event_map = {
    [102] = "Home",
    [139] = "Menu",
    [158] = "Back",
    [109] = "RPgFwd",  -- KEY_PAGEDOWN
    [104] = "RPgBack", -- KEY_PAGEUP
    [656] = "B6Key1", [657] = "B6Key2", [658] = "B6Key3", [659] = "B6Key4", [660] = "B6Key5",
}

function B6:init()
    self.screen = require("device/b6/framebuffer_einkd"):new{
        device = self,
        debug = logger.dbg,
    }
    self.powerd = require("device/b6/powerd"):new{ device = self }
    self.input = require("device/input"):new{
        device = self,
        input = require("device/b6/input_einkd"),
        event_map = B6.event_map,
    }
    -- the soft keys keep their meaning in every rotation (KOReader swaps page keys for side buttons)
    self.input:disableRotationMap()
    logger.info("B6: einkd surface", self.screen.conn.surface,
        string.format("%dx%d+%d+%d", self.screen.conn.w, self.screen.conn.h, self.screen.conn.x, self.screen.conn.y))
    -- the clock follows a time zone set in the Settings app at once (device/b6/timezone.lua)
    require("device/b6/timezone").install()
    Generic.init(self)
    -- KOReader limits panning to 2 frames/s on e-ink ("Use smaller panning rate"). einkd sends
    -- scrolled frames in A2 (scroll mode, Video), so the full rate (30/s) is the default here; the
    -- KOReader setting still overrides it (measured 2026-12-07: 2 -> ~25 frames/s while dragging).
    if not G_reader_settings:has("low_pan_rate") then
        self.screen.low_pan_rate = false
    end
end

function B6:supportsScreensaver() return true end

-- PREPARE_SLEEP: sleep screen, settings flushed, then SLEEP_READY. The damage messages of the
-- repaint are on the socket before SLEEP_READY, so einkd shows the sleep screen before it sleeps.
function B6:intoScreenSaver()
    local UIManager = require("ui/uimanager")
    if not self.screen_saver_mode then
        local Screensaver = require("ui/screensaver")
        Screensaver:setup()
        Screensaver:show()
    end
    UIManager:forceRePaint()
    self.powerd:beforeSuspend()
    local input = require("device/b6/input_einkd")
    if input.sleep_serial and einkd.conn then
        einkd.sleep_ready(einkd.conn, input.sleep_serial)
        input.sleep_serial = nil
    end
end

-- RESUMED
function B6:outofScreenSaver()
    if self.screen_saver_mode then
        local Screensaver = require("ui/screensaver")
        Screensaver:close()
    end
    self.powerd:afterResume()
end

function B6:setEventHandlers(UIManager)
    UIManager.event_handlers.IntoSS = function()
        self:intoScreenSaver()
    end
    UIManager.event_handlers.OutOfSS = function()
        self:outofScreenSaver()
    end
end

-- WiFi is managed by the system (service b6-wifi); KOReader only asks whether it is online.
function B6:initNetworkManager(NetworkMgr)
    function NetworkMgr:isWifiOn() return true end
    function NetworkMgr:isConnected() return true end
    function NetworkMgr:getNetworkInterfaceName() return "wlan0" end
end

return B6
