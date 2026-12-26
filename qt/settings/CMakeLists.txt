# b6-settings: Settings app (user b6) and its root helper. docs/system-app.md "Settings"
qt_add_executable(b6-settings main.cpp settings.cpp settings.h wifi.cpp wifi.h bluetooth.cpp bluetooth.h helper.cpp helper.h)
target_include_directories(b6-settings PRIVATE ${CMAKE_SOURCE_DIR}/../einkd)
qt_add_qml_module(b6-settings URI B6Settings VERSION 1.0
    QML_FILES qml/Main.qml qml/NavRow.qml qml/SwitchRow.qml qml/Btn.qml qml/Note.qml qml/Heading.qml qml/PagedList.qml
              qml/TopPage.qml qml/WifiPage.qml qml/NetworkPage.qml qml/CountryPage.qml qml/WifiAdvancedPage.qml
              qml/BluetoothPage.qml qml/BluetoothDevicePage.qml qml/DisplayPage.qml qml/SleepScreenPage.qml
              qml/PowerPage.qml qml/KeysPage.qml qml/KeyChoicePage.qml qml/Actions.js qml/TimePage.qml
              qml/ZonePage.qml qml/ClockPage.qml qml/LanguagePage.qml qml/InfoPage.qml qml/InfoRow.qml
              qml/UpdatePage.qml qml/StoragePage.qml qml/FactoryPage.qml qml/RescuePage.qml)
target_link_libraries(b6-settings PRIVATE Qt6::Quick Qt6::Network Qt6::DBus Qt6::GuiPrivate b6uiplugin)
# German: i18n/b6-settings_de.ts -> :/i18n (as b6-system); update with the b6-settings_lupdate target
qt_add_translations(b6-settings TS_FILES i18n/b6-settings_de.ts RESOURCE_PREFIX /i18n
    LUPDATE_OPTIONS -no-obsolete -locations none)
install(TARGETS b6-settings RUNTIME DESTINATION bin)

# root helper: plain C, no Qt (socket-activated per connection, b6-settings-helper.socket)
add_executable(b6-settings-helper helper/b6-settings-helper.c)
set_target_properties(b6-settings-helper PROPERTIES LINKER_LANGUAGE C)
install(TARGETS b6-settings-helper RUNTIME DESTINATION libexec)
