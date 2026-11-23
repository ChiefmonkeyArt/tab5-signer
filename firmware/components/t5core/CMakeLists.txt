# Shared signer core (../../../core) plus libsecp256k1.
set(ROOT ${CMAKE_CURRENT_LIST_DIR}/../../..)
set(SECP ${ROOT}/third_party/secp256k1)
file(GLOB CORE_SRC ${ROOT}/core/src/*.cpp)
file(GLOB QUIRC_SRC ${ROOT}/third_party/quirc/lib/*.c)
# Calls (stage 13): libpeer (WebRTC), libsrtp and speexdsp, vendored in third_party.
set(TP ${ROOT}/third_party)
file(GLOB SRTP_SRC ${TP}/libsrtp/srtp/*.c ${TP}/libsrtp/crypto/*/*.c)
set(PEER_SRC address.c agent.c base64.c dtls_srtp.c ice.c mdns.c peer.c peer_connection.c ports.c rtcp.c rtp.c
             sctp.c sdp.c socket.c stun.c utils.c)
list(TRANSFORM PEER_SRC PREPEND ${TP}/libpeer/src/)
set(SPX ${TP}/speexdsp/libspeexdsp)
set(SPX_SRC ${SPX}/mdf.c ${SPX}/preprocess.c ${SPX}/fftwrap.c ${SPX}/kiss_fft.c ${SPX}/kiss_fftr.c ${SPX}/filterbank.c)
idf_component_register(
    SRCS ${CORE_SRC} ${QUIRC_SRC} platform_esp.cpp ${SECP}/src/secp256k1.c ${SECP}/src/precomputed_ecmult.c ${SECP}/src/precomputed_ecmult_gen.c
         ${SRTP_SRC} ${PEER_SRC} ${SPX_SRC}
    INCLUDE_DIRS ${ROOT}/core/include ${SECP}/include
    PRIV_INCLUDE_DIRS ${ROOT}/third_party/quirc/lib ${TP}/libpeer/src ${TP}/libpeer/include
                      ${TP}/libsrtp/include ${TP}/libsrtp/shim ${TP}/libsrtp/crypto/include ${TP}/speexdsp/include
    REQUIRES mbedtls json lwip pthread esp_system esp_timer log freertos esp_hw_support)
set_source_files_properties(${SRTP_SRC} PROPERTIES
    COMPILE_DEFINITIONS "HAVE_CONFIG_H" INCLUDE_DIRECTORIES "${TP}/libsrtp"
    COMPILE_OPTIONS "-w;-Wno-incompatible-pointer-types")  # uint32_t is unsigned long on RISC-V
set_source_files_properties(${PEER_SRC} PROPERTIES
    COMPILE_DEFINITIONS "CONFIG_USE_LWIP=1;CONFIG_USE_USRSCTP=0;DISABLE_PEER_SIGNALING=1;AGENT_MAX_CANDIDATES=20;LOG_REDIRECT=1"
    COMPILE_OPTIONS "-Wno-sign-compare;-Wno-unused-variable;-Wno-unused-function;-Wno-pointer-sign;-Wno-format-truncation;-Wno-unused-but-set-variable;-Wno-switch;-Wno-discarded-qualifiers;-Wno-format;-Wno-incompatible-pointer-types")
set_source_files_properties(${SPX_SRC} PROPERTIES
    COMPILE_DEFINITIONS "HAVE_CONFIG_H" INCLUDE_DIRECTORIES "${SPX}" COMPILE_OPTIONS "-w")
target_compile_definitions(${COMPONENT_LIB} PRIVATE T5_HAVE_PEER=1)
set_source_files_properties(${SECP}/src/secp256k1.c ${SECP}/src/precomputed_ecmult.c ${SECP}/src/precomputed_ecmult_gen.c
    PROPERTIES COMPILE_DEFINITIONS "ENABLE_MODULE_EXTRAKEYS=1;ENABLE_MODULE_SCHNORRSIG=1;ENABLE_MODULE_ECDH=1;ECMULT_WINDOW_SIZE=4;COMB_BLOCKS=11;COMB_TEETH=6"
    COMPILE_OPTIONS "-Wno-unused-function")
set_source_files_properties(${QUIRC_SRC} PROPERTIES COMPILE_OPTIONS "-Wno-unused-variable;-Wno-sign-compare")
# Same version as the laptop build (../../../VERSION).
file(STRINGS ${ROOT}/VERSION T5_VERSION LIMIT_COUNT 1)
target_compile_definitions(${COMPONENT_LIB} PUBLIC T5_VERSION="${T5_VERSION}")

# FIPS mesh node (Rust, ../../../fips) for the ESP32-P4 (riscv32imafc-esp-espidf).
# Needs a pinned nightly with rust-src (std is built from source); see docs/FIPS.md.
# Without it, core/src/fips.cpp compiles to a stub and the Settings screen says so.
set(T5_FIPS_TOOLCHAIN nightly-2026-09-01)
find_program(T5_CARGO cargo HINTS $ENV{HOME}/.cargo/bin)
set(T5_FIPS_OK OFF)
if(T5_CARGO AND CONFIG_IDF_TARGET_ESP32P4)
  execute_process(COMMAND ${T5_CARGO} +${T5_FIPS_TOOLCHAIN} --version
                  RESULT_VARIABLE T5_FIPS_RC OUTPUT_QUIET ERROR_QUIET)
  if(T5_FIPS_RC EQUAL 0)
    set(T5_FIPS_OK ON)
  endif()
endif()
if(T5_FIPS_OK)
  set(FIPS_TRIPLE riscv32imafc-esp-espidf)
  set(FIPS_TARGET_DIR ${CMAKE_BINARY_DIR}/fips-target)
  set(FIPS_LIB ${FIPS_TARGET_DIR}/${FIPS_TRIPLE}/release/libt5fips.a)
  file(GLOB FIPS_RS ${ROOT}/fips/src/*.rs ${ROOT}/mls/src/*.rs)
  add_custom_command(
    OUTPUT ${FIPS_LIB}
    COMMAND ${CMAKE_COMMAND} -E env CARGO_TARGET_DIR=${FIPS_TARGET_DIR}
            "CARGO_TARGET_RISCV32IMAFC_ESP_ESPIDF_RUSTFLAGS=--cfg espidf_time64"
            ${T5_CARGO} +${T5_FIPS_TOOLCHAIN} build --release --locked --lib
            --target ${FIPS_TRIPLE} -Zbuild-std=std,panic_abort
            --manifest-path ${ROOT}/fips/Cargo.toml
    DEPENDS ${FIPS_RS} ${ROOT}/fips/Cargo.toml ${ROOT}/fips/Cargo.lock ${ROOT}/mls/Cargo.toml
    COMMENT "Building the FIPS node for the ESP32-P4 (cargo ${T5_FIPS_TOOLCHAIN})"
    VERBATIM)
  add_custom_target(t5fips_build DEPENDS ${FIPS_LIB})
  add_prebuilt_library(t5fips ${FIPS_LIB} REQUIRES pthread lwip newlib esp_hw_support)
  add_dependencies(t5fips t5fips_build)
  add_dependencies(${COMPONENT_LIB} t5fips_build)
  target_compile_definitions(${COMPONENT_LIB} PRIVATE T5_HAVE_FIPS=1)
  target_link_libraries(${COMPONENT_LIB} PUBLIC t5fips)
  message(STATUS "FIPS node: on (${T5_FIPS_TOOLCHAIN})")
else()
  message(STATUS "FIPS node: off (stub; install ${T5_FIPS_TOOLCHAIN} with rust-src)")
endif()
