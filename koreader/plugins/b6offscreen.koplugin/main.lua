--[[--
The image left on the screen after Shutdown (bigme-b6-linux, docs/settings-app.md step 7).

The power menu's Shutdown (b6-power) shows /var/lib/b6/off-screen.png if it exists, else the
system's default image /usr/local/share/b6/off-screen.png. This plugin (Settings > Screen >
Shutdown screen) turns any image KOReader can open into that file: scaled to fit the screen
(aspect kept, white around it), gray, PNG; "Default image" removes it again.
Env B6_OFF_IMAGE: other file (tests).

@module koplugin.b6offscreen
]]

local Device = require("device")
local WidgetContainer = require("ui/widget/container/widgetcontainer")
local logger = require("logger")
local _ = require("gettext")

if Device.model ~= "Bigme B6" then
    return { disabled = true }
end

local B6OffScreen = WidgetContainer:extend{
    name = "b6offscreen",
    is_doc_only = false,
}

-- not "path": KOReader's plugin loader sets plugin.path (the plugin directory) and replaced it (crash 2026-12-13)
function B6OffScreen.imagePath()
    return os.getenv("B6_OFF_IMAGE") or "/var/lib/b6/off-screen.png"
end

function B6OffScreen.isCustom()
    local lfs = require("libs/libkoreader-lfs")
    local size = lfs.attributes(B6OffScreen.imagePath(), "size")
    return size ~= nil and size > 0
end

--- Image file src -> gray PNG dst of w x h (the image scaled to fit, centred on white).
-- Returns true, or nil and a message.
function B6OffScreen.convert(src, dst, w, h)
    local BB = require("ffi/blitbuffer")
    local RenderImage = require("ui/renderimage")
    local bb = RenderImage:renderImageFile(src, false)
    if not bb then return nil, _("The image could not be read.") end
    local iw, ih = bb:getWidth(), bb:getHeight()
    local s = math.min(w / iw, h / ih)
    local sw, sh = math.max(1, math.min(w, math.floor(iw * s + 0.5))), math.max(1, math.min(h, math.floor(ih * s + 0.5)))
    bb = RenderImage:scaleBlitBuffer(bb, sw, sh)
    local canvas = BB.new(w, h, BB.TYPE_BB8)
    canvas:fill(BB.COLOR_WHITE)
    local x, y = math.floor((w - sw) / 2), math.floor((h - sh) / 2)
    local t = bb:getType()
    if t == BB.TYPE_BBRGB32 or t == BB.TYPE_BB8A then
        canvas:alphablitFrom(bb, x, y, 0, 0, sw, sh)
    else
        canvas:blitFrom(bb, x, y, 0, 0, sw, sh)
    end
    bb:free()
    local lfs = require("libs/libkoreader-lfs")
    lfs.mkdir((dst:match("^(.*)/[^/]*$")) or ".")
    local tmp = dst .. ".new"
    local ok = pcall(canvas.writePNG, canvas, tmp)
    canvas:free()
    if not ok or (lfs.attributes(tmp, "size") or 0) == 0 then
        os.remove(tmp)
        return nil, _("The image could not be saved.")
    end
    local r, err = os.rename(tmp, dst)
    if not r then os.remove(tmp); return nil, err end
    return true
end

function B6OffScreen:init()
    self.ui.menu:registerToMainMenu(self)
end

function B6OffScreen:choose()
    local UIManager = require("ui/uimanager")
    local InfoMessage = require("ui/widget/infomessage")
    local DocumentRegistry = require("document/documentregistry")
    local PathChooser = require("ui/widget/pathchooser")
    UIManager:show(PathChooser:new{
        select_directory = false,
        select_file = true,
        show_files = true,
        file_filter = function(f) return DocumentRegistry:isImageFile(f) end,
        path = G_reader_settings:readSetting("home_dir") or Device.home_dir,
        onConfirm = function(file)
            local ok, err = B6OffScreen.convert(file, B6OffScreen.imagePath(), Device.screen:getWidth(),
                Device.screen:getHeight())
            logger.info("b6offscreen:", file, ok and "set" or err)
            UIManager:show(InfoMessage:new{
                text = ok and _("Shown after the next Shutdown.") or err,
                timeout = ok and 3 or nil,
            })
        end,
    })
end

function B6OffScreen:addToMainMenu(menu_items)
    menu_items.b6_off_screen = {
        text = _("Shutdown screen"),
        sorting_hint = "screen",
        sub_item_table = {
            {
                text = _("Choose image…"),
                checked_func = B6OffScreen.isCustom,
                keep_menu_open = true,
                callback = function() self:choose() end,
            },
            {
                text = _("Default image"),
                checked_func = function() return not B6OffScreen.isCustom() end,
                keep_menu_open = true,
                callback = function(touchmenu_instance)
                    os.remove(B6OffScreen.imagePath())
                    if touchmenu_instance then touchmenu_instance:updateItems() end
                end,
            },
        },
    }
end

return B6OffScreen
