# B6 Qt apps (docs/system-app.md). Built inside an SDK root (qt/sdk.sh) by qt/build.sh.
cmake_minimum_required(VERSION 3.24)
project(b6qt LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
find_package(Qt6 6.8 REQUIRED COMPONENTS Core Gui Quick Network DBus)
# Qt6::GuiPrivate (QPA plugin) comes with Gui in 6.8
qt_standard_project_setup(REQUIRES 6.8)
add_compile_options(-Wall -Wextra -Werror)

add_subdirectory(hello)
add_subdirectory(common)
add_subdirectory(qpa)
add_subdirectory(einktest)
add_subdirectory(system)
add_subdirectory(launcher)
add_subdirectory(settings)
add_subdirectory(clockfont)
