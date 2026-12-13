cmake_minimum_required(VERSION 3.16)
project(lumen C)

# LUMEN_SDL=ON: PC preview build (needs SDL2). OFF: device build (fbdev + evdev).
option(LUMEN_SDL "Build the SDL preview instead of the device binary" OFF)

set(CMAKE_C_STANDARD 11)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

set(LV_CONF_PATH ${CMAKE_CURRENT_SOURCE_DIR}/lv_conf.h CACHE STRING "" FORCE)
set(LV_BUILD_CONF_PATH ${CMAKE_CURRENT_SOURCE_DIR}/lv_conf.h CACHE STRING "" FORCE)
set(CONFIG_LV_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(CONFIG_LV_BUILD_DEMOS OFF CACHE BOOL "" FORCE)
set(CONFIG_LV_USE_THORVG_INTERNAL OFF CACHE BOOL "" FORCE)
add_subdirectory(lib/lvgl)

if(LUMEN_SDL)
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(SDL2 REQUIRED sdl2)
  target_compile_definitions(lvgl PUBLIC LUMEN_SDL=1)
  target_include_directories(lvgl PUBLIC ${SDL2_INCLUDE_DIRS})
endif()
target_include_directories(lvgl PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_definitions(lvgl PUBLIC LV_CONF_INCLUDE_SIMPLE)

add_executable(lumen
  src/main.c src/platform.c src/sys.c src/apps.c src/config.c src/layout.c src/wallpaper.c src/ui.c src/drm_disp.c src/term.c src/font_term.c src/store.c)
target_compile_options(lumen PRIVATE -Wall -Wextra -Wno-unused-parameter)
target_link_libraries(lumen PRIVATE lvgl m util)
if(LUMEN_SDL)
  target_link_libraries(lumen PRIVATE ${SDL2_LIBRARIES})
endif()
