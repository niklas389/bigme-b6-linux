// Soft key actions (as ui/settings.c): [title, value]; apps are added as app:NAME. Not a .pragma library: the
// titles are translated in the importing page's context (qsTranslate, context "Actions").
function system() {
    return [[qsTranslate("Actions", "Menu"), "menu"], [qsTranslate("Actions", "Home"), "home"],
            [qsTranslate("Actions", "Back"), "back"], [qsTranslate("Actions", "Eink Center"), "overlay"],
            [qsTranslate("Actions", "Full refresh"), "refresh"], [qsTranslate("Actions", "Sleep"), "sleep"],
            [qsTranslate("Actions", "Frontlight"), "light"], [qsTranslate("Actions", "Next page"), "next"],
            [qsTranslate("Actions", "Prev. page"), "prev"], [qsTranslate("Actions", "Nothing"), "none"]]
}
// KOReader dispatcher ids (frontend/dispatcher.lua)
function koreader() {
    return [[qsTranslate("Actions", "Contents"), "ko:toc"], [qsTranslate("Actions", "Bookmarks"), "ko:bookmark_browser"],
            [qsTranslate("Actions", "Go to page"), "ko:go_to"], [qsTranslate("Actions", "Next chapter"), "ko:next_chapter"],
            [qsTranslate("Actions", "Prev. chapter"), "ko:prev_chapter"], [qsTranslate("Actions", "Book map"), "ko:book_map"],
            [qsTranslate("Actions", "Search"), "ko:fulltext_search"], [qsTranslate("Actions", "Night mode"), "ko:night_mode"],
            [qsTranslate("Actions", "KOReader menu"), "ko:show_menu"],
            [qsTranslate("Actions", "Bottom menu"), "ko:show_config_menu"], [qsTranslate("Actions", "History"), "ko:history"],
            [qsTranslate("Actions", "Frontlight dlg."), "ko:show_frontlight_dialog"]]
}
