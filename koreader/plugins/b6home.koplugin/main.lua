--[[--
The last book on the system home screen (bigme-b6-linux, docs/ui-design.md "Launcher").

Writes /var/lib/b6/lastbook (lines path=, title=, author=, percent=) when a book opens and when its
percentage changes, and the cover as lastbook.png (gray, fitted into 240 x 340) when it opens; the
launcher (b6-launcher) shows them. Its "Continue reading" leaves the book's path in
/run/b6/koreader-open and starts or focuses KOReader; this plugin opens that book when KOReader starts
and whenever it comes to the front (einkd VISIBLE -> event B6Visible, device/b6/input_einkd.lua).
Files are replaced atomically (written to NAME.new, renamed).
Env B6_LASTBOOK, B6_OPEN_REQUEST: other files (tests).

@module koplugin.b6home
]]

local Device = require("device")
local WidgetContainer = require("ui/widget/container/widgetcontainer")
local logger = require("logger")

if Device.model ~= "Bigme B6" then
    return { disabled = true }
end

local B6Home = WidgetContainer:extend{
    name = "b6home",
    is_doc_only = false,
    COVER_W = 240,
    COVER_H = 340,
}

function B6Home.lastbook() return os.getenv("B6_LASTBOOK") or "/var/lib/b6/lastbook" end
function B6Home.request() return os.getenv("B6_OPEN_REQUEST") or "/run/b6/koreader-open" end

local function mkdirs(path)
    local lfs = require("libs/libkoreader-lfs")
    local dir = path:match("^(.*)/[^/]*$")
    if dir and dir ~= "" and not lfs.attributes(dir, "mode") then
        mkdirs(dir)
        lfs.mkdir(dir)
    end
end

local function one_line(s)
    return (tostring(s or ""):gsub("[\r\n]+", ", "))
end

--- Write the state file; true or nil.
function B6Home.writeState(path, title, author, percent, file)
    file = file or B6Home.lastbook()
    mkdirs(file)
    local f = io.open(file .. ".new", "w")
    if not f then return end
    f:write("path=", one_line(path), "\n", "title=", one_line(title), "\n", "author=", one_line(author), "\n",
        "percent=", tostring(math.floor(percent or 0)), "\n")
    f:close()
    return os.rename(file .. ".new", file)
end

--- Cover BlitBuffer -> gray PNG fitted into COVER_W x COVER_H (aspect kept); frees bb. true or nil.
function B6Home.writeCover(bb, file)
    file = (file or B6Home.lastbook()) .. ".png"
    if not bb then os.remove(file); return end
    local BB = require("ffi/blitbuffer")
    local RenderImage = require("ui/renderimage")
    local iw, ih = bb:getWidth(), bb:getHeight()
    local s = math.min(B6Home.COVER_W / iw, B6Home.COVER_H / ih)
    local w, h = math.max(1, math.floor(iw * s + 0.5)), math.max(1, math.floor(ih * s + 0.5))
    bb = RenderImage:scaleBlitBuffer(bb, w, h)
    local out = BB.new(w, h, BB.TYPE_BB8)
    out:fill(BB.COLOR_WHITE)
    local t = bb:getType()
    if t == BB.TYPE_BBRGB32 or t == BB.TYPE_BB8A then out:alphablitFrom(bb, 0, 0, 0, 0, w, h)
    else out:blitFrom(bb, 0, 0, 0, 0, w, h) end
    bb:free()
    mkdirs(file)
    local ok = pcall(out.writePNG, out, file .. ".new")
    out:free()
    if not ok then os.remove(file .. ".new"); return end
    return os.rename(file .. ".new", file)
end

--- The book the launcher asked for (the request file is removed), or nil.
function B6Home.takeRequest(file)
    file = file or B6Home.request()
    local f = io.open(file, "r")
    if not f then return end
    local path = f:read("*l")
    f:close()
    os.remove(file)
    if path and path ~= "" then return path end
end

function B6Home:init()
    local UIManager = require("ui/uimanager")
    UIManager:nextTick(function() self:openRequested() end)     -- KOReader started by "Continue reading"
end

function B6Home:openRequested()
    local path = B6Home.takeRequest()
    if not path then return end
    if self.ui.document and self.ui.document.file == path then return end   -- already open
    local lfs = require("libs/libkoreader-lfs")
    if lfs.attributes(path, "mode") ~= "file" then
        logger.warn("b6home: requested book missing:", path)
        return
    end
    logger.info("b6home: opening", path)
    require("apps/reader/readerui"):showReader(path)
end

function B6Home:onB6Visible() self:openRequested() end

function B6Home:percent(page)
    local doc = self.ui.document
    local total = doc and doc:getPageCount()
    if not total or total < 1 then return 0 end
    page = page or (self.ui.getCurrentPage and self.ui:getCurrentPage()) or 1
    return math.floor(page * 100 / total)
end

function B6Home:save(page)
    local doc = self.ui.document
    if not doc then return end
    local props = self.ui.doc_props or {}
    local pc = self:percent(page)
    if self.saved_file == doc.file and self.saved_percent == pc then return end
    self.saved_file, self.saved_percent = doc.file, pc
    B6Home.writeState(doc.file, props.display_title or props.title, props.authors, pc)
end

function B6Home:onReaderReady()
    if not self.ui.document then return end
    self:save()
    local ok, bb = pcall(function()
        return require("apps/filemanager/filemanagerbookinfo"):getCoverImage(self.ui.document)
    end)
    B6Home.writeCover(ok and bb or nil)
end

function B6Home:onPageUpdate(page) self:save(page) end
function B6Home:onCloseDocument() self:save() end

return B6Home
