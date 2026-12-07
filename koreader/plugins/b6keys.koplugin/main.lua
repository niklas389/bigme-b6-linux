--[[--
Soft keys set to a KOReader action (bigme-b6-linux, docs/user-environment.md "Soft keys").

einkd maps the five soft keys to the actions in /etc/b6-keys.conf (lines "N=ACTION", set in the
system overlay's Keys page). A key set to "ko:ID" reaches KOReader as B6KeyN (device/b6/device.lua);
this plugin reads the file at that moment and runs the dispatcher action ID
(frontend/dispatcher.lua, e.g. toc, next_chapter, night_mode). Like other key bindings it works
while the reader or the file browser is in front (not inside an open menu).
Env B6_KEYS: other file (tests).

@module koplugin.b6keys
]]

local Device = require("device")
local InputContainer = require("ui/widget/container/inputcontainer")
local logger = require("logger")

if Device.model ~= "Bigme B6" then
    return { disabled = true }
end

local B6Keys = InputContainer:extend{
    name = "b6keys",
    is_doc_only = false,
}

--- Dispatcher action id of soft key n ("ko:ID" in the file), or nil.
function B6Keys.action(n, path)
    local f = io.open(path or os.getenv("B6_KEYS") or "/etc/b6-keys.conf", "r")
    if not f then return end
    local found
    for line in f:lines() do
        local k, id = line:match("^(%d)=ko:([%w_]+)%s*$")
        if k and tonumber(k) == n then found = id end
    end
    f:close()
    return found
end

function B6Keys:init()
    self.key_events = {}
    for n = 1, 5 do
        self.key_events["B6Key" .. n] = { { "B6Key" .. n }, event = "B6SoftKey", args = n }
    end
end

function B6Keys:onB6SoftKey(n)
    local id = B6Keys.action(n)
    logger.dbg("b6keys: soft key", n, "->", id)
    if not id then return true end
    local Dispatcher = require("dispatcher")
    Dispatcher:execute({ [id] = true })
    return true
end

return B6Keys
