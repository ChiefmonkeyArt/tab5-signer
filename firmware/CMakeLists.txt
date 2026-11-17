# Tab5 firmware (ESP-IDF 5.5, ESP32-P4).
cmake_minimum_required(VERSION 3.16)
set(EXTRA_COMPONENT_DIRS ${CMAKE_CURRENT_LIST_DIR}/../third_party/lvgl)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(tab5_signer)
