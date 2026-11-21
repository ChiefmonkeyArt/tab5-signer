# Shared signer core (../../../core) plus libsecp256k1.
set(ROOT ${CMAKE_CURRENT_LIST_DIR}/../../..)
set(SECP ${ROOT}/third_party/secp256k1)
file(GLOB CORE_SRC ${ROOT}/core/src/*.cpp)
file(GLOB QUIRC_SRC ${ROOT}/third_party/quirc/lib/*.c)
idf_component_register(
    SRCS ${CORE_SRC} ${QUIRC_SRC} platform_esp.cpp ${SECP}/src/secp256k1.c ${SECP}/src/precomputed_ecmult.c ${SECP}/src/precomputed_ecmult_gen.c
    INCLUDE_DIRS ${ROOT}/core/include ${SECP}/include
    PRIV_INCLUDE_DIRS ${ROOT}/third_party/quirc/lib
    REQUIRES mbedtls json lwip pthread esp_system esp_timer log freertos)
set_source_files_properties(${SECP}/src/secp256k1.c ${SECP}/src/precomputed_ecmult.c ${SECP}/src/precomputed_ecmult_gen.c
    PROPERTIES COMPILE_DEFINITIONS "ENABLE_MODULE_EXTRAKEYS=1;ENABLE_MODULE_SCHNORRSIG=1;ENABLE_MODULE_ECDH=1;ECMULT_WINDOW_SIZE=4;COMB_BLOCKS=11;COMB_TEETH=6"
    COMPILE_OPTIONS "-Wno-unused-function")
set_source_files_properties(${QUIRC_SRC} PROPERTIES COMPILE_OPTIONS "-Wno-unused-variable;-Wno-sign-compare")
# Same version as the laptop build (../../../VERSION).
file(STRINGS ${ROOT}/VERSION T5_VERSION LIMIT_COUNT 1)
target_compile_definitions(${COMPONENT_LIB} PUBLIC T5_VERSION="${T5_VERSION}")
