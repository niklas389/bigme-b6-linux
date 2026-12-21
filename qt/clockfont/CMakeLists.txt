# Digits of the sleep-screen clock in the system font, for einkd (which has no font renderer): one PGM atlas.
qt_add_executable(b6-clockfont main.cpp)
target_link_libraries(b6-clockfont PRIVATE Qt6::Gui)
install(TARGETS b6-clockfont RUNTIME DESTINATION bin)
