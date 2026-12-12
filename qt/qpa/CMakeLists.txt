# Qt platform plugin "einkd" (docs/system-app.md section 3): every top-level window is an einkd surface.
qt_add_plugin(qeinkd SHARED PLUGIN_TYPE platforms CLASS_NAME QEinkdIntegrationPlugin
    qeinkd.cpp qeinkd.h)
target_include_directories(qeinkd PRIVATE ${CMAKE_SOURCE_DIR}/../einkd)
target_link_libraries(qeinkd PRIVATE Qt6::Gui Qt6::GuiPrivate)
set_target_properties(qeinkd PROPERTIES LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/plugins/platforms)
install(TARGETS qeinkd LIBRARY DESTINATION lib/qt6/plugins/platforms)
