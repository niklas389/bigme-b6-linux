# Q1 panel test app for the einkd platform plugin (docs/system-app.md): taps, partial updates, full refresh on
# request, soft keys, sleep screen.
qt_add_executable(b6-qt-einktest main.cpp)
qt_add_qml_module(b6-qt-einktest URI B6EinkTest VERSION 1.0 QML_FILES Main.qml)
target_link_libraries(b6-qt-einktest PRIVATE Qt6::Quick)
install(TARGETS b6-qt-einktest RUNTIME DESTINATION bin)
