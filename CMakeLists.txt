# Laptop build: core library, tests and the simulator.
# The Tab5 firmware build lives in firmware/ (ESP-IDF).
cmake_minimum_required(VERSION 3.16)
project(tab5_signer C CXX)
file(STRINGS ${CMAKE_SOURCE_DIR}/VERSION T5_VERSION LIMIT_COUNT 1)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

find_package(PkgConfig REQUIRED)
find_package(Threads REQUIRED)
find_library(MBEDTLS mbedtls REQUIRED)
find_library(MBEDX509 mbedx509 REQUIRED)
find_library(MBEDCRYPTO mbedcrypto REQUIRED)
pkg_check_modules(CJSON REQUIRED libcjson)

# libsecp256k1 (vendored, v0.7.1)
set(SECP ${CMAKE_SOURCE_DIR}/third_party/secp256k1)
add_library(secp256k1 STATIC ${SECP}/src/secp256k1.c ${SECP}/src/precomputed_ecmult.c
                             ${SECP}/src/precomputed_ecmult_gen.c)
target_include_directories(secp256k1 PUBLIC ${SECP}/include)
target_compile_definitions(secp256k1 PRIVATE ENABLE_MODULE_EXTRAKEYS=1 ENABLE_MODULE_SCHNORRSIG=1
                           ENABLE_MODULE_ECDH=1 ECMULT_WINDOW_SIZE=15 COMB_BLOCKS=43 COMB_TEETH=6)

# quirc (vendored, ISC) for QR reading
file(GLOB QUIRC_SRC ${CMAKE_SOURCE_DIR}/third_party/quirc/lib/*.c)
add_library(quirc STATIC ${QUIRC_SRC})
target_include_directories(quirc PUBLIC ${CMAKE_SOURCE_DIR}/third_party/quirc/lib)

file(GLOB CORE_SRC ${CMAKE_SOURCE_DIR}/core/src/*.cpp)
add_library(t5core STATIC ${CORE_SRC} sim/src/platform_linux.cpp sim/src/file_storage.cpp)
target_include_directories(t5core PUBLIC core/include ${CJSON_INCLUDE_DIRS})
target_compile_options(t5core PRIVATE -Wall -Wextra -Wno-unused-parameter)
target_compile_definitions(t5core PUBLIC T5_VERSION="${T5_VERSION}")
target_link_libraries(t5core PUBLIC secp256k1 quirc ${MBEDTLS} ${MBEDX509} ${MBEDCRYPTO} ${CJSON_LIBRARIES}
                      Threads::Threads)

enable_testing()
add_executable(test_core tests/test_core.cpp)
target_link_libraries(test_core t5core)
add_test(NAME core COMMAND test_core ${CMAKE_SOURCE_DIR}/tests/nip44.vectors.json)

add_executable(t5cli sim/src/cli.cpp)
target_link_libraries(t5cli t5core)

option(T5_BUILD_GUI "Build the LVGL simulator (needs SDL2)" ON)
if(T5_BUILD_GUI)
  add_subdirectory(sim)
  # QR round trip test uses LVGL's QR encoder
  target_link_libraries(test_core lvgl)
  target_compile_definitions(test_core PRIVATE T5_TEST_QR=1)
endif()

add_executable(test_till tests/till/test_till.cpp)
target_include_directories(test_till PRIVATE sim/src)
target_link_libraries(test_till t5core)
add_executable(test_nwc tests/till/test_nwc.cpp)
target_link_libraries(test_nwc t5core)
add_executable(test_dm tests/dm/test_dm.cpp)
target_link_libraries(test_dm t5core)
target_include_directories(test_dm PRIVATE sim/src)
add_executable(test_quest tests/quest/test_quest.cpp)
target_link_libraries(test_quest t5core)
add_executable(test_update tests/update/test_update.cpp)
target_link_libraries(test_update t5core)
add_executable(test_mesh tests/mesh/test_mesh.cpp sim/src/file_storage.cpp)
target_link_libraries(test_mesh t5core)
target_include_directories(test_mesh PRIVATE sim/src)
add_executable(test_clanker tests/clanker/test_clanker.cpp sim/src/file_storage.cpp)
target_link_libraries(test_clanker t5core)
target_include_directories(test_clanker PRIVATE sim/src)
