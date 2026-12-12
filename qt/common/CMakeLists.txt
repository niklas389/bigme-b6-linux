# B6Ui: QML module shared by the B6 Qt apps (b6-system, b6-settings): design tokens (Style), Material Symbols
# code points (Icons), components (Icon, RoundToggle, Pills, LevelSlider, Keyboard) and the Frontlight singleton. Static, linked into each app.
set_source_files_properties(Style.qml Icons.qml PROPERTIES QT_QML_SINGLETON_TYPE TRUE)
qt_add_qml_module(b6ui URI B6Ui VERSION 1.0 STATIC
    SOURCES frontlight.h frontlight.cpp
    QML_FILES Style.qml Icons.qml Icon.qml RoundToggle.qml Pills.qml LevelSlider.qml Keyboard.qml)
target_link_libraries(b6ui PRIVATE Qt6::Quick)
