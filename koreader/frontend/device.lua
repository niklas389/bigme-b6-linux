-- bigme-b6-linux: replaces KOReader's frontend/device.lua in the overlay built by b6-koreader.
-- With einkd's socket present the B6 port is used, otherwise KOReader's own device probing.
local lfs = require("libs/libkoreader-lfs")

local sock = os.getenv("EINKD_SOCK") or "/run/einkd/display.sock"
if lfs.attributes(sock, "mode") == "socket" then
    local dev = require("device/b6/device")
    dev:init()
    return dev
end
return dofile((os.getenv("KO_DIR") or "/usr/lib/koreader") .. "/frontend/device.lua")
