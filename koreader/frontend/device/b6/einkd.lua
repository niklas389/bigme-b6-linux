--[[--
einkd display protocol v2 client for KOReader (LuaJIT FFI). Mirrors einkd/einkd_proto.h and
einkd/einkd_client.h of the bigme-b6-linux repo; docs/user-environment.md "einkd v2".

One connection = one surface. The connection is kept in M.conn, so the input backend can poll the
same socket the framebuffer backend opened.

@module device.b6.einkd
]]

local ffi = require("ffi")
local bit = require("bit")
local C = ffi.C

require("ffi/posix_h")

ffi.cdef[[
struct einkd_hdr { uint32_t magic; uint16_t type, len; };
struct einkd_hello { struct einkd_hdr h; uint16_t version, role; uint32_t flags; char name[32]; };
struct einkd_configure {
    struct einkd_hdr h; uint32_t surface;
    uint16_t x, y, w, h_, stride, pad; char shm[48];
};
struct einkd_damage { struct einkd_hdr h; uint16_t x, y, w, h_; uint16_t refresh, pad; };
struct einkd_event { uint32_t sec, usec; uint16_t type, code; int32_t value; };
struct einkd_input { struct einkd_hdr h; uint16_t count, pad; struct einkd_event ev[32]; };
struct einkd_sleep { struct einkd_hdr h; uint32_t serial, deadline_ms; };
struct einkd_ctl_reply { struct einkd_hdr h; int32_t status; char text[1024]; };
struct einkd_ctl_text { struct einkd_hdr h; uint16_t op, arg; char text[256]; };
struct einkd_profile { struct einkd_hdr h; uint16_t profile, flags; };
struct einkd_orient { struct einkd_hdr h; uint16_t rotation, pad; };
struct einkd_key { struct einkd_hdr h; uint16_t code, value, mods, pad; char text[8]; };
union einkd_msg {
    struct einkd_hdr h;
    struct einkd_configure configure;
    struct einkd_input input;
    struct einkd_sleep sleep;
    struct einkd_ctl_reply reply;
    struct einkd_profile profile;
    struct einkd_orient orient;
    struct einkd_key key;
};
]]

assert(ffi.sizeof("struct einkd_hello") == 48 and ffi.sizeof("struct einkd_configure") == 72
    and ffi.sizeof("struct einkd_damage") == 20 and ffi.sizeof("struct einkd_input") == 12 + 16 * 32
    and ffi.sizeof("struct einkd_sleep") == 16 and ffi.sizeof("struct einkd_profile") == 12
    and ffi.sizeof("struct einkd_orient") == 12 and ffi.sizeof("struct einkd_key") == 24, "einkd: struct sizes differ from einkd_proto.h")

local M = {
    VERSION = 2,
    MAGIC = 0x324b4945, -- "EIK2"
    ROLE_APP = 1, ROLE_LAUNCHER = 2, ROLE_STATUSBAR = 3, ROLE_CONTROL = 4,
    FL_FULLSCREEN = 1, FL_SLEEP = 2, FL_PROFILE = 4, FL_ROTATES = 8, FL_KEYS = 16,
    RF_AUTO = 0, RF_FULL = 1, RF_PARTIAL = 2, RF_UI = 3, RF_FAST = 4, RF_A2 = 5,
    HELLO = 1, DAMAGE = 2, SLEEP_READY = 3, SET_PROFILE = 5,
    CONFIGURE = 0x81, VISIBLE = 0x82, HIDDEN = 0x83, INPUT = 0x84,
    PREPARE_SLEEP = 0x85, RESUMED = 0x86, CTL_REPLY = 0x87, PROFILE = 0x89, ORIENT = 0x8c, KEY = 0x8d,
    CTL = 4, CTL_APP_POLICY = 10,
    -- refresh profiles (einkd.h); PROFILE_BACK drops the temporary (or with PERSIST the stored) one
    -- presets + custom (the app's own values, set with `einkctl app-policy`; docs/eink-center.md)
    PROFILES = { "default", "magazine", "comic", "video", "custom" }, -- index = profile number + 1
    PROFILE_BACK = 0xFFFF, PERSIST = 1,
    conn = nil,
}

local function sock_path()
    return os.getenv("EINKD_SOCK") or "/run/einkd/display.sock"
end
M.sock_path = sock_path

local function hdr(h, type_, ctype)
    h.magic = M.MAGIC
    h.type = type_
    h.len = ffi.sizeof(ctype)
end

local function send(conn, msg, ctype)
    return C.send(conn.fd, msg, ffi.sizeof(ctype), 0) == ffi.sizeof(ctype)
end

--- Receive one message (blocking unless timeout_ms >= 0). Returns the message type and the
--- union einkd_msg buffer (reused between calls), false + "timeout", or nil + error text.
function M.recv(conn, timeout_ms)
    if timeout_ms and timeout_ms >= 0 then
        local pfd = ffi.new("struct pollfd[1]")
        pfd[0].fd = conn.fd
        pfd[0].events = C.POLLIN
        local r = C.poll(pfd, 1, timeout_ms)
        if r == 0 then return false, "timeout" end
        if r < 0 then
            local e = ffi.errno()
            if e == C.EINTR then return false, "timeout" end
            return nil, "poll: errno " .. e
        end
    end
    local n = C.recv(conn.fd, conn.buf, ffi.sizeof(conn.buf), 0)
    if n == 0 then return nil, "einkd closed the connection" end
    if n < 0 then
        local e = ffi.errno()
        if e == C.EINTR or e == C.EAGAIN then return false, "timeout" end
        return nil, "recv: errno " .. e
    end
    if n < ffi.sizeof("struct einkd_hdr") or conn.buf.h.magic ~= M.MAGIC then
        return nil, "bad message"
    end
    return conn.buf.h.type, conn.buf
end

--- Connect, say HELLO, wait for CONFIGURE and map the surface (Y8, 0 = black, 255 = white).
--- Returns a connection table {fd, surface, x, y, w, h, stride, mem, len, buf} or raises an error.
function M.connect(role, flags, name)
    local fd = C.socket(C.AF_UNIX, bit.bor(C.SOCK_SEQPACKET, C.SOCK_CLOEXEC), 0)
    assert(fd >= 0, "einkd: socket() failed")
    local addr = ffi.new("struct sockaddr_un")
    addr.sun_family = C.AF_UNIX
    ffi.copy(addr.sun_path, sock_path())
    if C.connect(fd, ffi.cast("struct sockaddr *", addr), ffi.sizeof(addr)) ~= 0 then
        local e = ffi.errno()
        C.close(fd)
        error("einkd: cannot connect to " .. sock_path() .. " (errno " .. e .. "); is einkd running?")
    end
    local conn = { fd = fd, buf = ffi.new("union einkd_msg") }
    local hello = ffi.new("struct einkd_hello")
    hdr(hello.h, M.HELLO, "struct einkd_hello")
    hello.version = M.VERSION
    hello.role = role
    hello.flags = flags
    ffi.copy(hello.name, name:sub(1, 31))
    if not send(conn, hello, "struct einkd_hello") then
        C.close(fd)
        error("einkd: HELLO failed")
    end
    local t, msg = M.recv(conn, 5000)
    if t ~= M.CONFIGURE then
        C.close(fd)
        error("einkd: no CONFIGURE (" .. tostring(msg or t) .. ")")
    end
    local cf = msg.configure
    conn.surface, conn.x, conn.y = cf.surface, cf.x, cf.y
    conn.w, conn.h, conn.stride = cf.w, cf.h_, cf.stride
    local path = ffi.string(cf.shm, 48) -- full path (einkd's EINKD_SHM_DIR, default /dev/shm)
    path = path:match("^[^%z]*")
    local shm = C.open(path, bit.bor(C.O_RDWR, C.O_CLOEXEC))
    if shm < 0 then
        C.close(fd)
        error("einkd: cannot open " .. path .. " (errno " .. ffi.errno() .. ")")
    end
    conn.len = conn.stride * conn.h
    local mem = C.mmap(nil, conn.len, bit.bor(C.PROT_READ, C.PROT_WRITE), C.MAP_SHARED, shm, 0)
    C.close(shm)
    if ffi.cast("intptr_t", mem) == ffi.cast("intptr_t", C.MAP_FAILED) then
        C.close(fd)
        error("einkd: mmap failed (errno " .. ffi.errno() .. ")")
    end
    conn.mem = ffi.cast("uint8_t *", mem)
    M.conn = conn
    return conn
end

--- Surface coordinates; einkd treats w = h = 0 as "whole surface", so callers skip empty rects.
function M.damage(conn, x, y, w, h, refresh)
    local d = ffi.new("struct einkd_damage")
    hdr(d.h, M.DAMAGE, "struct einkd_damage")
    d.x, d.y, d.w, d.h_, d.refresh = x, y, w, h, refresh
    return send(conn, d, "struct einkd_damage")
end

function M.sleep_ready(conn, serial)
    local s = ffi.new("struct einkd_sleep")
    hdr(s.h, M.SLEEP_READY, "struct einkd_sleep")
    s.serial = serial
    return send(conn, s, "struct einkd_sleep")
end

--- Own refresh profile: number 0..3 (M.PROFILES) or M.PROFILE_BACK; flags M.PERSIST = store it as
--- the app's default (einkd keeps it per name), else only for this connection (e.g. one book).
function M.set_profile(conn, profile, flags)
    local p = ffi.new("struct einkd_profile")
    hdr(p.h, M.SET_PROFILE, "struct einkd_profile")
    p.profile, p.flags = profile, flags or 0
    return send(conn, p, "struct einkd_profile")
end

--- One control request on its own connection (role control; einkd_proto.h CTL_*). text: optional
--- (at most 255 bytes). Returns status (0 = ok, else errno) and the reply text, or nil + error.
function M.control(op, arg, text, timeout_ms)
    local fd = C.socket(C.AF_UNIX, bit.bor(C.SOCK_SEQPACKET, C.SOCK_CLOEXEC), 0)
    if fd < 0 then return nil, "socket() failed" end
    local addr = ffi.new("struct sockaddr_un")
    addr.sun_family = C.AF_UNIX
    ffi.copy(addr.sun_path, sock_path())
    local conn = { fd = fd, buf = ffi.new("union einkd_msg") }
    local function fail(why) C.close(fd); return nil, why end
    if C.connect(fd, ffi.cast("struct sockaddr *", addr), ffi.sizeof(addr)) ~= 0 then
        return fail("cannot connect to " .. sock_path())
    end
    local hello = ffi.new("struct einkd_hello")
    hdr(hello.h, M.HELLO, "struct einkd_hello")
    hello.version, hello.role = M.VERSION, M.ROLE_CONTROL
    ffi.copy(hello.name, "koreader-ctl")
    if not send(conn, hello, "struct einkd_hello") then return fail("HELLO failed") end
    local q = ffi.new("struct einkd_ctl_text")
    hdr(q.h, M.CTL, "struct einkd_ctl_text")
    q.op, q.arg = op, arg or 0
    local len = 12
    if text and #text > 0 then
        if #text > 255 then return fail("text too long") end
        ffi.copy(q.text, text)
        len = 12 + #text + 1
    end
    q.h.len = len
    if C.send(fd, q, len, 0) ~= len then return fail("send failed") end
    local t, msg = M.recv(conn, timeout_ms or 3000)
    if t ~= M.CTL_REPLY then return fail("no reply (" .. tostring(msg or t) .. ")") end
    local status, reply = msg.reply.status, ffi.string(msg.reply.text)
    C.close(fd)
    return status, reply
end

function M.profile_number(name)
    for i, n in ipairs(M.PROFILES) do
        if n == name then return i - 1 end
    end
end

function M.close(conn)
    if not conn then return end
    if conn.mem then
        C.munmap(conn.mem, conn.len)
        conn.mem = nil
    end
    if conn.fd and conn.fd >= 0 then
        C.close(conn.fd)
        conn.fd = -1
    end
    if M.conn == conn then M.conn = nil end
end

return M
