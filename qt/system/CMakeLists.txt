# b6-system: resident system app (status bar, quick menu, power menu, notices). docs/system-app.md
qt_add_executable(b6-system main.cpp systemstate.cpp systemstate.h actions.cpp actions.h)
target_include_directories(b6-system PRIVATE ${CMAKE_SOURCE_DIR}/../einkd)
set_source_files_properties(Style.qml Icons.qml PROPERTIES QT_QML_SINGLETON_TYPE TRUE)
qt_add_qml_module(b6-system URI B6System VERSION 1.0
    QML_FILES StatusBar.qml Overlay.qml Style.qml Icons.qml Icon.qml RoundToggle.qml Pills.qml LevelSlider.qml)
target_link_libraries(b6-system PRIVATE Qt6::Quick)
# German (Q5): i18n/b6-system_de.ts -> .qm embedded under :/i18n; the language follows LANG (main.cpp).
# Update the string list after source changes: cmake --build BUILD --target b6-system_lupdate (in the SDK root)
find_package(Qt6 REQUIRED COMPONENTS LinguistTools)
qt_add_translations(b6-system TS_FILES i18n/b6-system_de.ts RESOURCE_PREFIX /i18n
    LUPDATE_OPTIONS -no-obsolete -locations none)
install(TARGETS b6-system RUNTIME DESTINATION bin)
