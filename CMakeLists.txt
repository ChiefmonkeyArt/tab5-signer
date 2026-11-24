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

# FIPS mesh node (Rust, fips/). Built with cargo when it is installed;
# without it core/src/fips.cpp compiles to a stub.
option(T5_FIPS "Build the FIPS node (needs cargo)" ON)
find_program(CARGO cargo HINTS $ENV{HOME}/.cargo/bin)
if(T5_FIPS AND CARGO)
  set(FIPS_TARGET_DIR ${CMAKE_BINARY_DIR}/fips-target)
  set(FIPS_LIB ${FIPS_TARGET_DIR}/release/libt5fips.a)
  file(GLOB FIPS_RS ${CMAKE_SOURCE_DIR}/fips/src/*.rs ${CMAKE_SOURCE_DIR}/mls/src/*.rs)
  add_custom_command(
    OUTPUT ${FIPS_LIB}
    COMMAND ${CMAKE_COMMAND} -E env CARGO_TARGET_DIR=${FIPS_TARGET_DIR}
            ${CARGO} build --release --locked --lib --manifest-path ${CMAKE_SOURCE_DIR}/fips/Cargo.toml
    DEPENDS ${FIPS_RS} ${CMAKE_SOURCE_DIR}/fips/Cargo.toml ${CMAKE_SOURCE_DIR}/fips/Cargo.lock ${CMAKE_SOURCE_DIR}/mls/Cargo.toml
    COMMENT "Building the FIPS node (cargo)"
    VERBATIM)
  add_custom_target(t5fips_build DEPENDS ${FIPS_LIB})
  add_library(t5fips STATIC IMPORTED GLOBAL)
  set_target_properties(t5fips PROPERTIES IMPORTED_LOCATION ${FIPS_LIB})
  add_dependencies(t5fips t5fips_build)
  add_dependencies(t5core t5fips_build)
  target_compile_definitions(t5core PRIVATE T5_HAVE_FIPS=1)
  target_link_libraries(t5core PUBLIC t5fips ${CMAKE_DL_LIBS} m)
  message(STATUS "FIPS node: on (${CARGO})")
else()
  message(STATUS "FIPS node: off (stub)")
endif()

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
add_executable(test_cordn tests/cordn/test_cordn.cpp)
target_link_libraries(test_cordn t5core)
target_include_directories(test_cordn PRIVATE sim/src)
add_executable(test_teams tests/teams/test_teams.cpp)
target_link_libraries(test_teams t5core)
target_include_directories(test_teams PRIVATE sim/src)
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
add_executable(test_fips_dm tests/fips/test_fips_dm.cpp sim/src/file_storage.cpp)
target_link_libraries(test_fips_dm t5core)
target_include_directories(test_fips_dm PRIVATE sim/src)

# Calls (stage 13): libpeer (MIT) for WebRTC, libsrtp (BSD-3) for SRTP and
# speexdsp (BSD-3) for echo cancelling. All vendored, see third_party/*/VENDORED.md.
set(TP ${CMAKE_SOURCE_DIR}/third_party)
file(GLOB SRTP_SRC ${TP}/libsrtp/srtp/*.c ${TP}/libsrtp/crypto/*/*.c)
add_library(srtp2 STATIC ${SRTP_SRC})
target_include_directories(srtp2 PUBLIC ${TP}/libsrtp/include ${TP}/libsrtp/shim ${TP}/libsrtp/crypto/include
                           PRIVATE ${TP}/libsrtp)
target_compile_definitions(srtp2 PRIVATE HAVE_CONFIG_H)
target_link_libraries(srtp2 PUBLIC ${MBEDTLS} ${MBEDX509} ${MBEDCRYPTO})
set(PEER_SRC address.c agent.c base64.c dtls_srtp.c ice.c mdns.c peer.c peer_connection.c ports.c rtcp.c rtp.c
             sctp.c sdp.c socket.c stun.c utils.c)
list(TRANSFORM PEER_SRC PREPEND ${TP}/libpeer/src/)
add_library(peer STATIC ${PEER_SRC})
target_include_directories(peer PUBLIC ${TP}/libpeer/include PRIVATE ${TP}/libpeer/src ${CJSON_INCLUDE_DIRS})
target_compile_definitions(peer PRIVATE CONFIG_USE_USRSCTP=0 DISABLE_PEER_SIGNALING=1 AGENT_MAX_CANDIDATES=20 LOG_REDIRECT=1)
target_compile_options(peer PRIVATE -Wall -Wno-sign-compare -Wno-unused-variable -Wno-unused-function -Wno-pointer-sign -Wno-format-truncation -Wno-unused-but-set-variable -Wno-switch -Wno-discarded-qualifiers)
target_link_libraries(peer PUBLIC srtp2 ${CJSON_LIBRARIES} Threads::Threads)
set(SPX ${TP}/speexdsp/libspeexdsp)
add_library(speexdsp STATIC ${SPX}/mdf.c ${SPX}/preprocess.c ${SPX}/fftwrap.c ${SPX}/kiss_fft.c ${SPX}/kiss_fftr.c
                            ${SPX}/filterbank.c)
target_include_directories(speexdsp PUBLIC ${TP}/speexdsp/include PRIVATE ${SPX})
target_compile_definitions(speexdsp PRIVATE HAVE_CONFIG_H)
target_compile_options(speexdsp PRIVATE -w)
target_link_libraries(speexdsp PUBLIC m)
target_link_libraries(t5core PUBLIC peer speexdsp)
target_include_directories(t5core PRIVATE ${TP}/libpeer/src)
target_compile_definitions(t5core PRIVATE T5_HAVE_PEER=1)
