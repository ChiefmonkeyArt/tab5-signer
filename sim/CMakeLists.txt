# LVGL laptop simulator (SDL2).
find_package(PkgConfig REQUIRED)
pkg_check_modules(SDL2 REQUIRED sdl2)

set(LV_CONF_PATH ${CMAKE_SOURCE_DIR}/ui/lv_conf.h CACHE STRING "" FORCE)
set(LV_BUILD_CONF_PATH ${CMAKE_SOURCE_DIR}/ui/lv_conf.h)
file(GLOB_RECURSE LVGL_SRC ${CMAKE_SOURCE_DIR}/third_party/lvgl/src/*.c)
add_library(lvgl STATIC ${LVGL_SRC})
target_include_directories(lvgl PUBLIC ${CMAKE_SOURCE_DIR}/third_party/lvgl ${CMAKE_SOURCE_DIR}/third_party
                           ${CMAKE_SOURCE_DIR}/ui ${SDL2_INCLUDE_DIRS})
target_compile_definitions(lvgl PUBLIC LV_CONF_INCLUDE_SIMPLE=1 T5_SIM=1)
target_link_libraries(lvgl PUBLIC ${SDL2_LIBRARIES})

file(GLOB UI_SRC ${CMAKE_SOURCE_DIR}/ui/src/*.cpp ${CMAKE_SOURCE_DIR}/ui/fonts/*.c)
add_library(t5ui STATIC ${UI_SRC})
target_include_directories(t5ui PUBLIC ${CMAKE_SOURCE_DIR}/ui/include)
target_link_libraries(t5ui PUBLIC lvgl t5core)
target_compile_options(t5ui PRIVATE -Wall -Wno-unused-parameter)

add_executable(t5sim src/sim_main.cpp)
target_include_directories(t5sim PRIVATE src)
target_link_libraries(t5sim t5ui)
