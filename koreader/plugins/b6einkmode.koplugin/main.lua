--[[--
E-ink refresh mode per book (bigme-b6-linux, docs/user-environment.md "Refresh modes").

einkd keeps a refresh profile per app; KOReader connects with FL_PROFILE, so a choice in the
system overlay comes here (event B6EinkProfile) instead of being stored by einkd:
- with a book open: stored for the book (doc setting b6_eink_mode), applied while it is open;
- in the file browser: KOReader's app default (einkd stores it, SET_PROFILE with PERSIST).
Opening a book applies its own mode, else the mode for its file type (setting b6_eink_by_type;
comic archives default to "comic"), else the app default. Closing it returns to the app default.
Menu: Settings > Screen > E-ink refresh mode (book, defaults by file type, Custom settings).
"Custom" selects KOReader's Custom values, which are per app (einkd stores them; einkctl app-policy).
"Custom settings" (Eink Center step 6, docs/eink-center.md) changes them as the overlay's Advanced
page does: einkd selects Custom and tells KOReader (PROFILE), so the book (or, in the file browser,
the app default) is set to Custom. The values shown are the ones in effect (preset or Custom).

@module koplugin.b6einkmode
]]

local WidgetContainer = require("ui/widget/container/widgetcontainer")
local logger = require("logger")
local util = require("util")
local _ = require("gettext")

local ok, einkd = pcall(require, "device/b6/einkd")
if not ok then
    return { disabled = true }
end

local LABELS = {
    default = _("Default (fast, text)"),
    magazine = _("Magazine (HD, finer gray)"),
    comic = _("Comic (REGAL, least ghosting)"),
    video = _("Video (fastest, black and white)"),
    custom = _("Custom (KOReader's own display settings)"),
}
-- Custom values: policy key, menu title, choices {label, value} (as ui/overlay.c's Advanced page)
local OFF_ON = { { _("Off"), "0" }, { _("On"), "1" } }
local LEVELS = { { _("Off"), "0" }, { "20", "20" }, { "40", "40" }, { "60", "60" } }
local SETTINGS = {
    { "mode", _("Waveform"), { { _("Fast"), "fast" }, { "A2", "extreme" }, { "HD", "hd" }, { "Regal", "regal" } } },
    { "auto_clean", _("Auto clean"), OFF_ON },
    { "clean_every", _("Full refresh every"), { { _("Off"), "0" }, { "3", "3" }, { "6", "6" }, { "12", "12" } } },
    { "scroll", _("Scroll in A2"), OFF_ON },
    { "contrast", _("Contrast"), { { "-30", "-30" }, { "0", "0" }, { "+20", "20" }, { "+40", "40" }, { "+60", "60" } } },
    { "brightness", _("Brightness"), { { "-40", "-40" }, { "-20", "-20" }, { "0", "0" }, { "+20", "20" }, { "+40", "40" } } },
    { "dark", _("Dark level"), LEVELS },
    { "bleach", _("Bleach"), LEVELS },
    { "text_enhance", _("Text enhance"), LEVELS },
    { "anti_flicker", _("Anti-flicker"), OFF_ON },
}
local TYPE_DEFAULTS = { cbz = "comic", cbr = "comic", cb7 = "comic", cbt = "comic" }
local TYPES = { "epub", "pdf", "djvu", "cbz", "cbr", "cb7", "cbt", "fb2", "mobi", "txt" }

local B6EinkMode = WidgetContainer:extend{
    name = "b6einkmode",
    is_doc_only = false,
}

local function by_type()
    local t = G_reader_settings:readSetting("b6_eink_by_type")
    if t == nil then
        t = util.tableDeepCopy(TYPE_DEFAULTS)
    end
    return t
end

local function send(name, flags)
    if not einkd.conn then return end
    local n = name and einkd.profile_number(name) or einkd.PROFILE_BACK
    logger.dbg("b6einkmode: profile", name or "back", flags or 0)
    einkd.set_profile(einkd.conn, n, flags or 0)
end

function B6EinkMode:init()
    self.ui.menu:registerToMainMenu(self)
end

function B6EinkMode:suffix()
    local file = self.ui.document and self.ui.document.file
    return file and util.getFileNameSuffix(file):lower()
end

--- Mode of the open book: its own, else by file type, else nil (app default).
function B6EinkMode:bookMode()
    if not self.ui.document then return end
    local own = self.ui.doc_settings and self.ui.doc_settings:readSetting("b6_eink_mode")
    if own then return own, "book" end
    local t = by_type()[self:suffix() or ""]
    if t then return t, "type" end
end

function B6EinkMode:apply()
    local mode = self:bookMode()   -- first value only: the second says where it came from
    send(mode)
end

function B6EinkMode:onReaderReady()
    self:apply()
    -- a book restores its own rotation: the system rotation wins (KOReader follows the system, Q6)
    local ok_in, input = pcall(require, "device/b6/input_einkd")
    if ok_in then require("ui/uimanager"):nextTick(input.applyRotation) end
end

function B6EinkMode:onCloseDocument() send(nil) end

--- Overlay choice (einkd PROFILE).
function B6EinkMode:onB6EinkProfile(name)
    if self.ui.document then
        self.ui.doc_settings:saveSetting("b6_eink_mode", name)
        send(name)
    else
        send(name, einkd.PERSIST)
    end
    return true
end

--- The focused app's (KOReader's) policy in effect: {key = value}, read at most once a second
--- (a menu asks every item).
local policy_cache, policy_time = nil, 0
function B6EinkMode.policy()
    local now = os.time()
    if policy_cache and now - policy_time < 1 then return policy_cache end
    local status, text = einkd.control(einkd.CTL_APP_POLICY, 0, nil)
    local p = {}
    if status == 0 then
        for k, v in text:gmatch("(%S+)=(%S+)") do p[k] = v end
    else
        logger.warn("b6einkmode: app policy:", status, text)
    end
    policy_cache, policy_time = p, now
    return p
end

--- Set one Custom value (selects Custom; einkd's PROFILE then stores it for the book).
function B6EinkMode.setCustom(key, value)
    local status, text = einkd.control(einkd.CTL_APP_POLICY, 0, key .. "=" .. value)
    policy_cache = nil
    if status ~= 0 then logger.warn("b6einkmode: set", key, value, status, text) end
    return status == 0
end

function B6EinkMode:customMenu()
    local items = {}
    for _i, s in ipairs(SETTINGS) do
        local key, title, choices = s[1], s[2], s[3]
        local sub = {}
        for _i, c in ipairs(choices) do
            sub[#sub + 1] = {
                text = c[1],
                radio = true,
                checked_func = function() return B6EinkMode.policy()[key] == c[2] end,
                callback = function() B6EinkMode.setCustom(key, c[2]) end,
            }
        end
        items[#items + 1] = {
            text_func = function()
                local v = B6EinkMode.policy()[key]
                for _i, c in ipairs(choices) do
                    if c[2] == v then return title .. ": " .. c[1] end
                end
                return title .. (v and (": " .. v) or "")
            end,
            sub_item_table = sub,
        }
    end
    return {
        text_func = function()
            local p = B6EinkMode.policy().preset
            return p == "custom" and _("Custom settings (in use)") or _("Custom settings")
        end,
        help_text = _("KOReader's own display values. Changing one selects Custom for this book (in the file browser: as KOReader's default)."),
        sub_item_table = items,
    }
end

function B6EinkMode:addToMainMenu(menu_items)
    if not self.ui.document then
        menu_items.b6_eink_mode = {
            text = _("E-ink refresh mode"),
            sorting_hint = "screen",
            sub_item_table = { self:customMenu() },
        }
        return
    end
    local function book_item(name)
        return {
            text = LABELS[name],
            radio = true,
            checked_func = function()
                return self.ui.doc_settings:readSetting("b6_eink_mode") == name
            end,
            callback = function()
                self.ui.doc_settings:saveSetting("b6_eink_mode", name)
                self:apply()
            end,
        }
    end
    local function type_menu(suffix)
        local items = {
            {
                text = _("App default"),
                radio = true,
                checked_func = function() return by_type()[suffix] == nil end,
                callback = function()
                    local t = by_type()
                    t[suffix] = nil
                    G_reader_settings:saveSetting("b6_eink_by_type", t)
                    self:apply()
                end,
            },
        }
        for _i, name in ipairs(einkd.PROFILES) do
            items[#items + 1] = {
                text = LABELS[name],
                radio = true,
                checked_func = function() return by_type()[suffix] == name end,
                callback = function()
                    local t = by_type()
                    t[suffix] = name
                    G_reader_settings:saveSetting("b6_eink_by_type", t)
                    self:apply()
                end,
            }
        end
        return items
    end
    local sub = {
        {
            text_func = function()
                local t = by_type()[self:suffix() or ""]
                return t and _("By file type: ") .. LABELS[t] or _("By file type / app default")
            end,
            radio = true,
            checked_func = function()
                return self.ui.doc_settings:readSetting("b6_eink_mode") == nil
            end,
            callback = function()
                self.ui.doc_settings:delSetting("b6_eink_mode")
                self:apply()
            end,
        },
    }
    for _i, name in ipairs(einkd.PROFILES) do
        sub[#sub + 1] = book_item(name)
    end
    sub[#sub].separator = true
    local types = {}
    for _i, suffix in ipairs(TYPES) do
        types[#types + 1] = {
            text_func = function()
                local t = by_type()[suffix]
                return suffix:upper() .. ": " .. (t and LABELS[t] or _("App default"))
            end,
            sub_item_table = type_menu(suffix),
        }
    end
    sub[#sub + 1] = { text = _("Defaults by file type"), sub_item_table = types, separator = true }
    sub[#sub + 1] = self:customMenu()
    menu_items.b6_eink_mode = {
        text = _("E-ink refresh mode"),
        sorting_hint = "screen",
        sub_item_table = sub,
    }
end

return B6EinkMode
