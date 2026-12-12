# b6-system: resident system app (status bar; quick menu, power menu later). docs/system-app.md
qt_add_executable(b6-system main.cpp systemstate.cpp systemstate.h actions.cpp actions.h)
target_include_directories(b6-system PRIVATE ${CMAKE_SOURCE_DIR}/../einkd)
set_source_files_properties(Style.qml Icons.qml PROPERTIES QT_QML_SINGLETON_TYPE TRUE)
qt_add_qml_module(b6-system URI B6System VERSION 1.0
    QML_FILES StatusBar.qml Overlay.qml Style.qml Icons.qml Icon.qml RoundToggle.qml Pills.qml LevelSlider.qml)
target_link_libraries(b6-system PRIVATE Qt6::Quick)
install(TARGETS b6-system RUNTIME DESTINATION bin)
