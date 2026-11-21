# Tab5 firmware (ESP-IDF 5.5, ESP32-P4).
cmake_minimum_required(VERSION 3.16)
set(EXTRA_COMPONENT_DIRS ${CMAKE_CURRENT_LIST_DIR}/../third_party/lvgl)
# One version for the laptop and the Tab5 (shown in Settings, checked by updates).
file(STRINGS ${CMAKE_CURRENT_LIST_DIR}/../VERSION PROJECT_VER LIMIT_COUNT 1)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(tab5_signer)
