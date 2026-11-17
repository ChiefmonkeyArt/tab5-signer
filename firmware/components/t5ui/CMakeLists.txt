# Shared LVGL touch interface (../../../ui).
set(ROOT ${CMAKE_CURRENT_LIST_DIR}/../../..)
file(GLOB UI_SRC ${ROOT}/ui/src/*.cpp ${ROOT}/ui/fonts/*.c)
idf_component_register(SRCS ${UI_SRC} INCLUDE_DIRS ${ROOT}/ui/include REQUIRES lvgl t5core)
