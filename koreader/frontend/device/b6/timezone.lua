--[[--
KOReader follows the system time zone (bigme-b6-linux, docs/settings-app.md step 6).

musl reads /etc/localtime once per process (TZ unset) and keeps that zone, so a zone set later in
the Settings app would only reach KOReader after a restart. The system zone is the target of the
/etc/localtime link; check() sets TZ to it whenever it changed (musl then loads that file), and
install() runs check() before every os.date and os.time: one readlink per call, the zone applies at
once. Env B6_LOCALTIME: other link (tests).

@module device.b6.timezone
]]

local ffi = require("ffi")

-- may already be declared by KOReader's ffi modules: a second declaration is an error, so each alone
for _, decl in ipairs{
    "int setenv(const char *, const char *, int);",
    "void tzset(void);",
} do pcall(ffi.cdef, decl) end
pcall(ffi.cdef, "long readlink(const char *, char *, unsigned long);")

local M = {
    link = os.getenv("B6_LOCALTIME") or "/etc/localtime",
}

local buf = ffi.new("char[1024]")

--- The zone file the link points to (absolute), or nil if it is not a link.
function M.target(link)
    link = link or M.link
    local n = tonumber(ffi.C.readlink(link, buf, 1023))
    if not n or n <= 0 then return end
    local t = ffi.string(buf, n)
    if t:sub(1, 1) ~= "/" then
        t = (link:match("^(.*)/[^/]*$") or ".") .. "/" .. t
    end
    return t
end

--- Apply the system zone if it changed since the last call; true if it was applied.
function M.check()
    local t = M.target()
    if not t or t == M.current then return false end
    M.current = t
    ffi.C.setenv("TZ", t, 1)
    ffi.C.tzset()
    return true
end

function M.install()
    if M.installed then return end
    M.installed = true
    local date, time = os.date, os.time
    os.date = function(...) M.check(); return date(...) end -- luacheck: ignore
    os.time = function(...) M.check(); return time(...) end -- luacheck: ignore
    M.check()
end

return M
