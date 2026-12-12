# Q0 smoke test: a QML window with the software scene graph; --grab FILE renders one frame to a PNG and exits.
qt_add_executable(b6-qt-hello main.cpp)
qt_add_qml_module(b6-qt-hello URI B6Hello VERSION 1.0 QML_FILES Main.qml)
target_link_libraries(b6-qt-hello PRIVATE Qt6::Quick)
install(TARGETS b6-qt-hello RUNTIME DESTINATION bin)
