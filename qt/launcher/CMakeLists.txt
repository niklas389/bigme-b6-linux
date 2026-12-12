# b6-launcher: home screen (Qt port of Niklas's inkpad-office launcher, commit 98c2509). docs/system-app.md
qt_add_executable(b6-launcher main.cpp launcher.cpp launcher.h weather.cpp weather.h)
target_include_directories(b6-launcher PRIVATE ${CMAKE_SOURCE_DIR}/../einkd)
qt_add_qml_module(b6-launcher URI B6Launcher VERSION 1.0
    QML_FILES qml/Main.qml qml/Tile.qml qml/ReadingCard.qml qml/SmallButton.qml qml/IconButton.qml
              qml/HomeEditor.qml qml/ClockWidget.qml qml/WeatherWidget.qml qml/WeatherSettings.qml
              qml/WeatherDetails.qml qml/WeatherSubView.qml qml/Keyboard.qml
    RESOURCES icons/weather/clear.png icons/weather/cloudy.png icons/weather/fog.png icons/weather/night.png
              icons/weather/partly.png icons/weather/partly_night.png icons/weather/rain.png icons/weather/snow.png
              icons/weather/thunder.png
              icons/ui/humidity.png icons/ui/humidity_white.png icons/ui/plus.png icons/ui/plus_white.png
              icons/ui/pressure.png icons/ui/pressure_white.png icons/ui/rain.png icons/ui/rain_white.png
              icons/ui/refresh.png icons/ui/refresh_white.png icons/ui/settings.png icons/ui/settings_white.png
              icons/ui/sunrise.png icons/ui/sunrise_white.png icons/ui/sunset.png icons/ui/sunset_white.png
              icons/ui/thermometer.png icons/ui/thermometer_white.png icons/ui/uv.png icons/ui/uv_white.png
              icons/ui/visibility.png icons/ui/visibility_white.png icons/ui/wind.png icons/ui/wind_white.png)
target_link_libraries(b6-launcher PRIVATE Qt6::Quick Qt6::Network Qt6::GuiPrivate)
install(TARGETS b6-launcher RUNTIME DESTINATION bin)
