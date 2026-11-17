# Shared signer core (../../../core) plus libsecp256k1.
set(ROOT ${CMAKE_CURRENT_LIST_DIR}/../../..)
set(SECP ${ROOT}/third_party/secp256k1)
file(GLOB CORE_SRC ${ROOT}/core/src/*.cpp)
idf_component_register(
    SRCS ${CORE_SRC} platform_esp.cpp ${SECP}/src/secp256k1.c ${SECP}/src/precomputed_ecmult.c ${SECP}/src/precomputed_ecmult_gen.c
    INCLUDE_DIRS ${ROOT}/core/include ${SECP}/include
    REQUIRES mbedtls json lwip pthread esp_system esp_timer log freertos)
set_source_files_properties(${SECP}/src/secp256k1.c ${SECP}/src/precomputed_ecmult.c ${SECP}/src/precomputed_ecmult_gen.c
    PROPERTIES COMPILE_DEFINITIONS "ENABLE_MODULE_EXTRAKEYS=1;ENABLE_MODULE_SCHNORRSIG=1;ENABLE_MODULE_ECDH=1;ECMULT_WINDOW_SIZE=4;COMB_BLOCKS=11;COMB_TEETH=6"
    COMPILE_OPTIONS "-Wno-unused-function")
