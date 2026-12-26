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
    -- WiFi on/off through the system service b6-wifi (polkit rule for group b6), networks in Settings
    hasWifiToggle = yes,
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
    -- external keyboard (input_einkd.lua: which of its keys arrive, and as what)
    [14] = "Backspace", [15] = "Tab", [28] = "Press", [103] = "Up", [105] = "Left", [106] = "Right",
    [107] = "End", [108] = "Down", [111] = "Del",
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

-- KOReader calls these when a text field gets and loses the focus: the external keyboard types then, else its
-- keys turn pages
function B6:startTextInput() require("device/b6/input_einkd").text_active = true end
function B6:stopTextInput() require("device/b6/input_einkd").text_active = false end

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

-- WiFi is the system service b6-wifi (CONNSYS, wpa_supplicant, DHCP; the system app's quick menu
-- switches it too). On = the unit's marker file; connected = wlan0 associated (operstate "up").
-- KOReader switches it with systemctl (polkit: group b6 may start/stop b6-wifi.service); the
-- connectivity check after turnOnWifi waits for the association (up to 45 s). Networks and
-- passwords stay in the Settings app (hasWifiManager = no). Before 2026-12-13 KOReader was told
-- "always on, always connected" without a toggle, and plugins (SimpleUI) showed WiFi as off.
B6.wifi_marker = os.getenv("B6_WIFI_MARKER") or "/run/openrc/started/b6-wifi"
B6.wifi_systemctl = os.getenv("B6_SYSTEMCTL") or "systemctl"

local function wifi_unit(verb)
    -- in the background: CONNSYS start takes seconds, the UI keeps running
    os.execute(B6.wifi_systemctl .. " --no-ask-password " .. verb .. " b6-wifi.service >/dev/null 2>&1 &")
end

function B6:initNetworkManager(NetworkMgr)
    function NetworkMgr:getNetworkInterfaceName() return "wlan0" end
    function NetworkMgr:isWifiOn()
        local f = io.open(B6.wifi_marker, "r")
        if f then f:close() end
        return f ~= nil
    end
    function NetworkMgr:isConnected()
        return self:isWifiOn() and self:sysfsInterfaceOperational()
    end
    function NetworkMgr:turnOnWifi(complete_callback)
        wifi_unit("start")
        if complete_callback then complete_callback() end
    end
    function NetworkMgr:turnOffWifi(complete_callback)
        wifi_unit("stop")
        if complete_callback then complete_callback() end
    end
end

return B6
