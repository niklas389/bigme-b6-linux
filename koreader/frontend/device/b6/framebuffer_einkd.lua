--[[--
Framebuffer backend: a full-screen einkd surface (Y8 = BB8, no conversion). KOReader's refresh
classes map to einkd's; einkd picks the waveform (profile) and queues the panel updates.

@module device.b6.framebuffer_einkd
]]

local BB = require("ffi/blitbuffer")
local einkd = require("device/b6/einkd")

local framebuffer = {
    conn = nil,
}

function framebuffer:init()
    -- FL_ROTATES: the surface stays portrait in every system rotation; KOReader draws rotated itself
    -- (ORIENT -> input_einkd.applyRotation) and gets portrait touch, which its gesture detector rotates
    self.conn = einkd.connect(einkd.ROLE_APP,
        einkd.FL_FULLSCREEN + einkd.FL_SLEEP + einkd.FL_PROFILE + einkd.FL_ROTATES + einkd.FL_KEYS, "koreader")
    local c = self.conn
    self.bb = BB.new(c.w, c.h, BB.TYPE_BB8, c.mem, c.stride, c.stride)
    self.bb:fill(BB.COLOR_WHITE)
    framebuffer.parent.init(self)
end

local function damage(fb, refresh, x, y, w, h)
    if not fb.conn then return end
    x, y, w, h = fb.bb:getBoundedRect(x, y, w, h)
    x, y, w, h = fb.bb:getPhysicalRect(x, y, w, h)
    if not w or not h or w <= 0 or h <= 0 then return end -- einkd reads 0 x 0 as "everything"
    einkd.damage(fb.conn, x, y, w, h, refresh)
end

function framebuffer:refreshFullImp(x, y, w, h) damage(self, einkd.RF_FULL, x, y, w, h) end
function framebuffer:refreshPartialImp(x, y, w, h) damage(self, einkd.RF_PARTIAL, x, y, w, h) end
function framebuffer:refreshFlashPartialImp(x, y, w, h) damage(self, einkd.RF_FULL, x, y, w, h) end
function framebuffer:refreshUIImp(x, y, w, h) damage(self, einkd.RF_UI, x, y, w, h) end
function framebuffer:refreshFlashUIImp(x, y, w, h) damage(self, einkd.RF_FULL, x, y, w, h) end
function framebuffer:refreshFastImp(x, y, w, h) damage(self, einkd.RF_FAST, x, y, w, h) end
function framebuffer:refreshA2Imp(x, y, w, h) damage(self, einkd.RF_A2, x, y, w, h) end
-- einkd orders the updates itself
function framebuffer:refreshWaitForLastImp() end

function framebuffer:close()
    if self.bb then
        self.bb:free()
        self.bb = nil
    end
    -- closing the connection removes the surface; einkd keeps the last image on the panel
    einkd.close(self.conn)
    self.conn = nil
end

return require("ffi/framebuffer"):extend(framebuffer)
