#!/usr/bin/env python3
"""Self-test for the KOReader port (koreader/, rootfs/overlay/usr/local/sbin/b6-koreader).

1. b6-koreader builds its overlay (B6_KO_DRYRUN=1) from a fake KOReader tree: every entry linked,
   frontend/device.lua and frontend/device/b6 replaced by the port, the port's plugins next to
   KOReader's, dotfiles included.
2. With Alpine's KOReader package (aarch64, unpacked in work/src/apk-koreader/x) and a musl
   sysroot with libgcc/libstdc++ (work/ko-sysroot, see below), under qemu-aarch64: the port's Lua
   modules against a host einkd with a fake panel (tools/tests/test_einkd.py):
   - powerd: intensity/warmth <-> cold/warm channels; sync takes over a level set by someone else
     (state file B6LIGHT_STATE): on with its intensity/warmth, off with the kept "on" level;
   - framebuffer_einkd: full-screen surface 1072x1448, drawing + refreshPartial -> einkd update
     of exactly that rect, pixels in the screen dump; empty rects send nothing;
   - input_einkd: tap -> MT-B events in screen coordinates, soft key -> EV_KEY;
     einkctl sleep -> fake key IntoSS (10000), SLEEP_READY ends the handshake at once (not by
     einkd's 2 s timeout); einkctl resume -> OutOfSS (10001);
   - plugins/b6einkmode (fake ReaderUI, a .cbz book): opening applies "comic" (by file type);
     einkctl app-profile (the overlay) -> PROFILE -> stored in the book's settings and applied, not
     stored by einkd; closing the book returns to the app default.
   - device/b6/timezone: os.date follows a change of the /etc/localtime link at once;
   - plugins/b6offscreen: an image (PNG, 100x135) -> gray PNG of the screen size, scaled to fit and
     centred on white; an unreadable file -> nil and a message, the old image kept;
   - plugins/b6home: last-book state file (one line per field), cover fitted into 240x340 (none: the
     file removed), the launcher's open request read once.
   Skipped (with the reason) when the package, the sysroot or qemu-aarch64-static is missing.

Sysroot: the device's /lib and /usr/lib without /usr/lib/koreader, e.g.
  ssh root@b6 'tar -C / -cf - lib usr/lib --exclude=usr/lib/koreader' | tar -C work/ko-sysroot -xf -
"""
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, "..", ".."))
sys.path.insert(0, HERE)
import test_einkd as T  # noqa: E402

LAUNCHER = os.path.join(REPO, "rootfs", "overlay", "usr", "local", "sbin", "b6-koreader")
PORT = os.path.join(REPO, "koreader")
KO = os.environ.get("KO_PKG", os.path.join(REPO, "work", "src", "apk-koreader", "x", "usr", "lib", "koreader"))
SYSROOT = os.environ.get("KO_SYSROOT", os.path.join(REPO, "work", "ko-sysroot"))

LUA = r'''
require("setupkoenv")
local function out(...) io.stdout:write("T ", table.concat({...}, " "), "\n"); io.stdout:flush() end

local P = require("device/b6/powerd")
local c, w = P.channels(100, 0); assert(c == 210 and w == 0, "channels 100/0")
c, w = P.channels(50, 50); assert(c == 150 and w == 150, "channels 50/50: " .. c .. " " .. w)
c, w = P.channels(100, 25); assert(c == 210 and w == 105, "channels 100/25: " .. c .. " " .. w)
c, w = P.channels(100, 75); assert(c == 105 and w == 210, "channels 100/75: " .. c .. " " .. w)
assert(P.level(10) == 36 and P.level(20) == 72 and P.pct(36) == 10 and P.pct(198) == 84, "Bigme curve")
local i, wa = P.fromChannels(150, 150); assert(i == 50 and wa == 50, "fromChannels")
i, wa = P.fromChannels(105, 210); assert(i == 100 and wa == 75, "fromChannels warm")
assert(P.fromChannels(0, 0) == 0)
local st = os.getenv("B6LIGHT_STATE")
local function put(path, s) local f = assert(io.open(path, "w")); f:write(s); f:close() end
local o = setmetatable({ hw_cold = 0, hw_warm = 0, hw_intensity = 0, is_fl_on = false, fl_intensity = 20 }, { __index = P })
put(st, "150 150\n")
assert(o:isFrontlightOn() and o.fl_intensity == 50 and o.fl_warmth == 50, "sync on")
put(st, "0 0\n"); put(st .. ".on", "72 0\n")
assert(not o:isFrontlightOn() and o.fl_intensity == 20 and o.fl_warmth == 0, "sync off: " .. o.fl_intensity)

local BB = require("ffi/blitbuffer")
local einkd = require("device/b6/einkd")
local fb = require("device/b6/framebuffer_einkd"):new{}
out("surface", fb.conn.w, fb.conn.h, fb.conn.x, fb.conn.y)
fb.bb:paintRect(100, 200, 50, 60, BB.COLOR_BLACK)
fb:refreshPartial(100, 200, 50, 60)
fb:refreshUI(5000, 5000, 10, 10) -- outside: nothing sent
out("drawn")

-- WiFi: state from b6-wifi's marker and wlan0's operstate; switched with systemctl in the background
local B6 = require("device/b6/device")
assert(B6:hasWifiToggle() and not B6:hasWifiManager(), "wifi toggle")
local marker, wlog = os.getenv("B6_WIFI_MARKER"), os.getenv("B6_WIFI_LOG")
local NM = { sysfsInterfaceOperational = function() return true end }
B6:initNetworkManager(NM)
assert(NM:getNetworkInterfaceName() == "wlan0")
assert(not NM:isWifiOn() and not NM:isConnected(), "wifi off without the marker")
local called = 0
local function waitlog(want)
    for _i = 1, 100 do
        local f = io.open(wlog, "r")
        local s = f and f:read("*a") or ""
        if f then f:close() end
        if s:find(want, 1, true) then return end
        os.execute("sleep 0.1")
    end
    error("systemctl not called: " .. want)
end
NM:turnOnWifi(function() called = called + 1 end)
waitlog("--no-ask-password start b6-wifi.service")
put(marker, "")
assert(called == 1 and NM:isWifiOn() and NM:isConnected(), "wifi on")
NM.sysfsInterfaceOperational = function() return false end
assert(NM:isWifiOn() and not NM:isConnected(), "on, not associated")
NM:turnOffWifi(function() called = called + 1 end)
waitlog("--no-ask-password stop b6-wifi.service")
os.remove(marker)
assert(called == 2 and not NM:isWifiOn(), "wifi off")
out("wifi ok")

-- external keyboard: page turns in a book, typing in a text field
do
    local input = require("device/b6/input_einkd")
    local typed = ""
    package.loaded["ui/uimanager"] = { nextTick = function(_, f) f() end,
        sendEvent = function(_, ev) assert(ev.handler == "onTextInput"); typed = typed .. ev.args[1] end }
    local function k(code, value, mods, text)
        local e = input.key(code, value, mods or 0, text or "")
        if not e then return "-" end
        assert(#e == 2 and e[2].type == 0, "SYN")
        assert(B6.event_map[e[1].code], "code not in the event map")
        return B6.event_map[e[1].code] .. e[1].value
    end
    assert(k(57, 1, 0, " ") == "RPgFwd1" and k(57, 0, 0, " ") == "RPgFwd0", "space")
    assert(k(57, 1, 1, " ") == "RPgBack1" and k(57, 0) == "RPgBack0", "shift + space")
    assert(k(106, 1) == "RPgFwd1" and k(106, 2) == "RPgFwd2" and k(106, 0) == "RPgFwd0" and k(105, 1) == "RPgBack1")
    assert(k(105, 0) == "RPgBack0" and k(1, 1) == "Back1" and k(1, 0) == "Back0" and k(59, 1) == "Menu1" and k(59, 0) == "Menu0")
    assert(k(30, 1, 0, "a") == "-" and k(30, 0) == "-" and k(106, 1, 2) == "-" and typed == "")
    B6:startTextInput()
    assert(k(30, 1, 0, "a") == "-" and k(57, 1, 0, " ") == "-" and k(39, 1, 0, "ö") == "-" and k(46, 1, 2, "c") == "-")
    assert(typed == "a ö", typed)
    assert(k(14, 1) == "Backspace1" and k(14, 2) == "Backspace1" and k(14, 0) == "Backspace0" and k(106, 1) == "Right1")
    assert(k(28, 1) == "Press1" and k(28, 0) == "Press0")
    B6:stopTextInput()
    assert(k(106, 0) == "Right0" and k(106, 1) == "RPgFwd1" and k(106, 0) == "RPgFwd0")
    package.loaded["ui/uimanager"] = nil
end

-- refresh mode plugin with a fake reader; the overlay's PROFILE goes to it via a stub UIManager
local store = {}
G_reader_settings = { readSetting = function() end, saveSetting = function() end }
local plugin
package.loaded["ui/uimanager"] = {
    nextTick = function(_, f) f() end,
    broadcastEvent = function(_, ev)
        if not plugin[ev.handler] then return end   -- e.g. B6Visible: not this plugin's
        plugin[ev.handler](plugin, unpack(ev.args, 1, ev.args.n))
        out("profile", ev.args[1], tostring(store.b6_eink_mode))
    end,
}
plugin = dofile("plugins/b6einkmode.koplugin/main.lua"):new{ ui = {
    menu = { registerToMainMenu = function() end },
    document = { file = "/root/Books/x.CBZ" },
    doc_settings = {
        readSetting = function(_, k) return store[k] end,
        saveSetting = function(_, k, v) store[k] = v end,
        delSetting = function(_, k) store[k] = nil end,
    },
} }
plugin:onReaderReady()
out("ready")
local closing = false

local input = require("device/b6/input_einkd")
local deadline = os.time() + 60
local rot = nil
while os.time() < deadline do
    local ok, evs = input.waitForEvent(1, 0)
    if ok == nil then out("lost"); os.exit(1) end
    -- ORIENT (system rotation): the first one (after CONFIGURE) silently, then every change
    if input.rotation ~= rot then if rot ~= nil then out("rot", input.rotation) end; rot = input.rotation end
    if ok then
        for _, e in ipairs(evs) do
            out("ev", e.type, e.code, e.value)
            if e.type == 1 and e.code == 659 and e.value == 0 then
                -- Custom settings menu (Eink Center step 6): titles show the values in effect; a
                -- choice sets KOReader's Custom value in einkd
                local items = {}
                plugin:addToMainMenu(items)
                local sub = items.b6_eink_mode.sub_item_table
                local custom = sub[#sub]
                out("menu", custom.text_func(), custom.sub_item_table[5].text_func())
                custom.sub_item_table[5].sub_item_table[3].callback()      -- Contrast +20
                out("custom set")
            end
            if e.type == 1 and e.code == 10000 then
                einkd.sleep_ready(einkd.conn, input.sleep_serial)
                out("sleep_ready")
            elseif e.type == 1 and e.code == 10001 then
                out("resumed")
                plugin:onCloseDocument()
                out("closed")
                closing = true
            elseif closing and e.type == 1 then
                fb:close()
                os.exit(0)
            end
        end
    end
end
out("timeout")
os.exit(1)
'''


def overlay(dst, ko, extra_env=None):
    env = dict(os.environ, KO_DIR=ko, B6_KO_PORT=PORT, B6_KO_OVERLAY=dst, B6_KO_DRYRUN="1")
    env.update(extra_env or {})
    return subprocess.run(["sh", LAUNCHER], env=env, capture_output=True, text=True)


def test_overlay(t):
    ko = os.path.join(t, "ko")
    for d in ("frontend/device/kobo", "ffi", "plugins/hello.koplugin"):
        os.makedirs(os.path.join(ko, d))
    for f in ("luajit", "reader.lua", ".hidden", "ffi/x.lua", "frontend/device.lua", "frontend/ui.lua",
              "frontend/device/input.lua"):
        open(os.path.join(ko, f), "w").close()
    os.chmod(os.path.join(ko, "luajit"), 0o755)
    o = os.path.join(t, "ov")
    r = overlay(o, ko)
    assert r.returncode == 0, r
    link = lambda p: os.readlink(os.path.join(o, p))
    assert link("reader.lua") == ko + "/reader.lua" and link(".hidden") == ko + "/.hidden"
    assert link("ffi") == ko + "/ffi" and not os.path.islink(os.path.join(o, "frontend"))
    assert link("frontend/ui.lua") == ko + "/frontend/ui.lua"
    assert link("frontend/device.lua") == PORT + "/frontend/device.lua"
    assert link("frontend/device/b6") == PORT + "/frontend/device/b6"
    assert link("frontend/device/kobo") == ko + "/frontend/device/kobo"
    assert link("frontend/device/input.lua") == ko + "/frontend/device/input.lua"
    assert not os.path.islink(os.path.join(o, "plugins"))
    assert link("plugins/hello.koplugin") == ko + "/plugins/hello.koplugin"
    assert link("plugins/b6einkmode.koplugin") == PORT + "/plugins/b6einkmode.koplugin"
    assert overlay(o, ko).returncode == 0, "rebuild over an existing overlay"
    assert overlay(o, os.path.join(t, "none")).returncode == 1, "missing KOReader not detected"


def test_lua(t):
    exe, ctl = os.path.join(t, "einkd"), os.path.join(t, "einkctl")
    T.cc(exe, "einkd.c")
    T.cc(ctl, "einkctl.c")
    o = os.path.join(t, "kov")
    assert overlay(o, KO).returncode == 0
    script = os.path.join(t, "t.lua")
    open(script, "w").write(LUA)
    kbd = os.path.join(t, "kbd7")
    os.mkfifo(kbd)
    srv = T.Server(exe, t, env={"EINKD_SLEEP_SETTLE_MS": "300", "EINKD_KBD": os.path.join(t, "kbd?")})   # short settle: an answer ends well before 2 s
    lua = None
    try:
        fake = os.path.join(t, "systemctl")
        open(fake, "w").write('#!/bin/sh\necho "$@" >> "%s"\n' % os.path.join(t, "wifi.log"))
        os.chmod(fake, 0o755)
        env = dict(srv.env, LD_LIBRARY_PATH="/usr/lib:/lib", B6LIGHT_STATE=os.path.join(t, "light"),
                   B6_WIFI_MARKER=os.path.join(t, "wifi.on"), B6_WIFI_LOG=os.path.join(t, "wifi.log"),
                   B6_SYSTEMCTL=fake)
        lua = subprocess.Popen(["qemu-aarch64-static", "-L", SYSROOT, "./luajit", script], cwd=o, env=env,
                               stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)

        def line(timeout=60):
            end = time.time() + timeout
            while time.time() < end:
                s = lua.stdout.readline()
                if s.startswith("T "):            # skip KOReader's own output
                    return s[2:].strip()
                if s:
                    continue
                if lua.poll() is not None:
                    raise AssertionError("lua exited: " + lua.stderr.read())
            raise AssertionError("no output from lua")

        def until(want, timeout=20):
            seen = []
            end = time.time() + timeout
            while time.time() < end:
                s = line(timeout)
                seen.append(s)
                if s == want:
                    return seen
            raise AssertionError((want, seen))

        first = line(120)
        assert first == "surface 1072 1448 0 0", (first, lua.stdout.read() if lua.poll() is not None else "")
        assert line() == "drawn"
        assert line() == "wifi ok"
        ups = srv.drain(1.0)
        # the first frame goes out inside einkd's focus GC16 (it waits for the app's first frame), not
        # as an update of its own
        assert any("mode=0x4 " in u and u.endswith(T.FULL) for u in ups), ups
        assert not any(T.panel(100, 200, 50, 60) in u for u in ups), ups
        scr = srv.screen()
        assert scr[200 * T.W + 100] == 0 and scr[259 * T.W + 149] == 0 and scr[199 * T.W + 100] == 255, (scr[200 * T.W + 100], scr[259 * T.W + 149], scr[199 * T.W + 100], ups)

        def ko_profile():
            out = subprocess.run([ctl, "list"], env=srv.env, capture_output=True, text=True, timeout=10).stdout
            return next(l for l in out.splitlines() if " koreader " in l).rsplit("profile=", 1)[1]

        def wait_profile(want):
            end = time.time() + 10
            while ko_profile() != want:
                assert time.time() < end, (want, ko_profile())
                time.sleep(0.1)

        assert line() == "ready"
        wait_profile("comic")                                   # .cbz -> comic by file type
        subprocess.run([ctl, "app-profile", "magazine"], env=srv.env, check=True, capture_output=True, timeout=10)
        assert line() == "profile magazine magazine"            # stored for the book
        wait_profile("magazine")
        state = os.path.join(t, "policies")
        assert not os.path.exists(state) or "koreader" not in open(state).read(), "einkd stored KOReader's choice"

        srv.tap(300, 400)
        seen = until("ev 0 0 0")
        assert "ev 3 %d 300" % T.PX in seen and "ev 3 %d 400" % T.PY in seen, seen
        r = subprocess.run([ctl, "keys", "5=next", "4=ko:toc"], env=srv.env, capture_output=True, timeout=10)
        assert r.returncode == 0, r
        srv.key(T.KEY_VOLUP)                                    # key 5 = next: page down -> RPgFwd
        assert "ev 1 109 1" in until("ev 1 109 0")
        kw = os.open(kbd, os.O_WRONLY)                          # external keyboard: space turns the page
        for v in (1, 0):
            os.write(kw, struct.pack("<qqHHi", 0, 0, 1, 57, v))
        assert "ev 1 109 1" in until("ev 1 109 0")
        os.close(kw)
        srv.key(T.KEY_VOLDOWN)                                  # key 4 = ko:toc -> B6Key4
        assert "ev 1 659 1" in until("ev 1 659 0")
        # the Lua side then uses the Custom settings menu (magazine in effect: contrast 0)
        assert line() == "menu Custom settings Contrast: 0"
        seen = until("custom set")
        pol = subprocess.run([ctl, "app-policy"], env=srv.env, capture_output=True, text=True, timeout=10).stdout
        assert " preset=custom " in pol and " contrast=20 " in pol, pol
        until("profile custom custom")                          # einkd PROFILE -> stored for the book
        wait_profile("custom")

        # system rotation: KOReader keeps its portrait surface (FL_ROTATES) and learns the rotation (ORIENT)
        subprocess.run([ctl, "rotate", "1"], env=srv.env, check=True, capture_output=True, timeout=10)
        until("rot 1")
        lst = subprocess.run([ctl, "list"], env=srv.env, capture_output=True, text=True, timeout=10).stdout
        assert "1072x1448" in next(l for l in lst.splitlines() if " koreader " in l), lst
        subprocess.run([ctl, "rotate", "0"], env=srv.env, check=True, capture_output=True, timeout=10)
        until("rot 0")

        t0 = time.time()
        r = subprocess.run([ctl, "sleep"], env=srv.env, capture_output=True, text=True, timeout=10)
        took = time.time() - t0
        assert r.returncode == 0, r
        seen = until("sleep_ready")
        assert "ev 1 10000 1" in seen, seen
        assert took < 1.9, "SLEEP_READY did not end the handshake (%.1f s)" % took
        subprocess.run([ctl, "resume"], env=srv.env, check=True, capture_output=True, timeout=10)
        assert "ev 1 10001 1" in until("resumed")
        assert line() == "closed"
        wait_profile("default")                                 # book closed: app default
        srv.key(T.KEY_VOLUP)
        assert lua.wait(30) == 0
    finally:
        if lua and lua.poll() is None:
            lua.kill()
        srv.stop()


LUA_TZ_OFF = r'''
require("setupkoenv")
G_reader_settings = { isTrue = function() return false end, readSetting = function() end }
local T = require("device/b6/timezone")
local d = os.getenv("TDIR")
T.install()
assert(os.date("!%H", 0) == "00")
assert(os.date("%z", 0) == "+0100", "Berlin: " .. os.date("%z", 0))
os.remove(d .. "/localtime"); assert(os.execute("ln -s " .. d .. "/zi/America/New_York " .. d .. "/localtime"))
assert(os.date("%z", 0) == "-0500", "New York: " .. os.date("%z", 0))
assert(os.time{ year = 1970, month = 1, day = 1, hour = 0 } == 5 * 3600, "os.time in the new zone")

package.loaded["device"] = { model = "Bigme B6", home_dir = d }
local P = dofile("plugins/b6offscreen.koplugin/main.lua")
P.path = "plugins/b6offscreen.koplugin"     -- KOReader's PluginLoader sets this on every plugin (it replaced P.path())
assert(P.isCustom() == false or P.isCustom() == true, "isCustom after the loader")
local out = d .. "/state/off-screen.png"
assert(P.convert(d .. "/src.png", out, 200, 300))
local bb = require("ui/renderimage"):renderImageFile(out, false)
assert(bb:getWidth() == 200 and bb:getHeight() == 300, "size")
local function px(x, y) return bb:getPixel(x, y):getColor8().a end
assert(px(100, 5) == 255, "white above: " .. px(100, 5))
assert(px(20, 150) < 16, "black left: " .. px(20, 150))
assert(math.abs(px(180, 150) - 128) < 16, "gray right: " .. px(180, 150))
assert(px(100, 294) == 255, "white below")
local ok, err = P.convert(d .. "/nothing.png", out, 200, 300)
assert(ok == nil and err, "unreadable file")
assert(require("ui/renderimage"):renderImageFile(out, false):getWidth() == 200, "old image kept")

local H = dofile("plugins/b6home.koplugin/main.lua")
local lb = d .. "/b6/lastbook"
assert(H.writeState("/books/a.epub", "A\ntitle", "X\nY", 42.7, lb))
local f = assert(io.open(lb)); local txt = f:read("*a"); f:close()
assert(txt == "path=/books/a.epub\ntitle=A, title\nauthor=X, Y\npercent=42\n", txt)
local BB = require("ffi/blitbuffer")
local src = BB.new(480, 600, BB.TYPE_BB8); src:fill(BB.COLOR_BLACK)
assert(H.writeCover(src, lb))
local c = require("ui/renderimage"):renderImageFile(lb .. ".png", false)
assert(c:getWidth() == 240 and c:getHeight() == 300, "cover " .. c:getWidth() .. "x" .. c:getHeight())
H.writeCover(nil, lb)
assert(not io.open(lb .. ".png"), "cover kept without one")
local rq = d .. "/open"
assert(H.takeRequest(rq) == nil)
f = assert(io.open(rq, "w")); f:write("/books/b.epub\n"); f:close()
assert(H.takeRequest(rq) == "/books/b.epub" and not io.open(rq), "request taken once")
print("T ok")
'''


def test_lua_tz_offscreen(t):
    o = os.path.join(t, "kov2")
    assert overlay(o, KO).returncode == 0
    for z in ("Europe/Berlin", "America/New_York"):
        os.makedirs(os.path.join(t, "zi", os.path.dirname(z)), exist_ok=True)
        shutil.copy(os.path.join("/usr/share/zoneinfo", z), os.path.join(t, "zi", z))
    os.symlink(os.path.join(t, "zi", "Europe", "Berlin"), os.path.join(t, "localtime"))
    import test_ui
    test_ui.png(os.path.join(t, "src.png"), 100, 135, lambda x, y: 0 if x < 50 else 128)
    script = os.path.join(t, "tz.lua")
    open(script, "w").write(LUA_TZ_OFF)
    # KOReader's own libs first: qemu -L falls back to the host's (x86) library for one the sysroot lacks
    env = dict(os.environ, LD_LIBRARY_PATH="libs:/usr/lib:/lib", TDIR=t, B6_LOCALTIME=os.path.join(t, "localtime"))
    env.pop("TZ", None)
    r = subprocess.run(["qemu-aarch64-static", "-L", SYSROOT, "./luajit", script], cwd=o, env=env,
                       capture_output=True, text=True, timeout=300)
    assert r.returncode == 0 and "T ok" in r.stdout, (r.stdout[-2000:], r.stderr[-2000:])


def test_b6keys_plugin(t):
    """plugins/b6keys with host Lua and stubs: B6KeyN runs the file's ko: action of key N."""
    if not shutil.which("lua"):
        print("  b6keys plugin check skipped (no host lua)")
        return
    keys = os.path.join(t, "keys")
    with open(keys, "w") as f:
        f.write("# x\n1=menu\n4=ko:toc\n5=ko:next_chapter\n")
    script = r'''
local ran = {}
package.preload["device"] = function() return { model = "Bigme B6" } end
package.preload["logger"] = function() return { dbg = function() end } end
package.preload["dispatcher"] = function()
    return { execute = function(_, s) for k in pairs(s) do ran[#ran + 1] = k end end }
end
package.preload["ui/widget/container/inputcontainer"] = function()
    return { extend = function(_, o) o.__index = o; o.new = function(c) local i = setmetatable({}, c); i:init(); return i end; return o end }
end
local P = dofile(arg[1])
local p = P:new()
assert(p.key_events.B6Key4[1][1] == "B6Key4" and p.key_events.B6Key4.args == 4)
assert(P.action(4) == "toc" and P.action(5) == "next_chapter" and P.action(1) == nil and P.action(2) == nil)
p:onB6SoftKey(4); p:onB6SoftKey(1); p:onB6SoftKey(5)
assert(#ran == 2 and ran[1] == "toc" and ran[2] == "next_chapter", table.concat(ran, ","))
print("ok")
'''
    r = subprocess.run(["lua", "-", os.path.join(PORT, "plugins", "b6keys.koplugin", "main.lua")], input=script,
                       capture_output=True, text=True, env=dict(os.environ, B6_KEYS=keys), timeout=30)
    assert r.stdout.strip() == "ok", r


def test_lua_pitfalls():
    """KOReader crashes from 2026-12-13: a loop variable `_` hides gettext's `_` in closures made in the loop
    (b6einkmode "Defaults by file type"); PluginLoader sets plugin.path/name, so a module function of that name
    is replaced by a string (b6offscreen "Shutdown screen")."""
    for root, _d, files in os.walk(PORT):
        for f in files:
            if not f.endswith(".lua"):
                continue
            src = open(os.path.join(root, f)).read()
            if 'require("gettext")' in src:
                assert not re.search(r"\bfor\s+_\s*,", src), f + ": loop variable _ hides gettext"
            if "koplugin" in root:
                assert not re.search(r"^function\s+\w+[.:](path|name|fullname|disabled)\s*\(", src, re.M), \
                    f + ": plugin function name taken by PluginLoader"


def main():
    test_lua_pitfalls()
    subprocess.run(["sh", "-n", LAUNCHER], check=True)
    subprocess.run(["bash", "-n", os.path.join(PORT, "build-apk.sh")], check=True)
    with tempfile.TemporaryDirectory() as t:
        test_overlay(t)
        test_b6keys_plugin(t)
    why = None
    if not shutil.which("cc"):
        why = "no host cc"
    elif not shutil.which("qemu-aarch64-static"):
        why = "no qemu-aarch64-static"
    elif not os.path.exists(os.path.join(KO, "luajit")):
        why = "no KOReader package in " + KO
    elif not os.path.exists(os.path.join(SYSROOT, "usr", "lib", "libgcc_s.so.1")):
        why = "no sysroot " + SYSROOT
    if why:
        print("koreader-b6 self-test OK (overlay; Lua part SKIPPED: %s)" % why)
        return
    with tempfile.TemporaryDirectory() as t:
        test_lua(t)
    with tempfile.TemporaryDirectory() as t:
        test_lua_tz_offscreen(t)
    print("koreader-b6 self-test OK")


if __name__ == "__main__":
    sys.exit(main())
