set(CMAKE_C_STANDARD 11)
set(CMAKE_C_EXTENSIONS ON)
set(NIMBLE third_party/nimble)
set(MBEDTLS third_party/mbedtls)
include_directories(SYSTEM
  ${NIMBLE}/nimble/include ${NIMBLE}/nimble/host/include ${NIMBLE}/nimble/host/services/gap/include
  ${NIMBLE}/nimble/host/services/gatt/include ${NIMBLE}/nimble/transport/include ${NIMBLE}/porting/nimble/include
  ${MBEDTLS}/include)
add_compile_definitions(MBEDTLS_CONFIG_FILE="bt_mbedtls_config.h")

file(GLOB NIMBLE_HOST_SRCS ${NIMBLE}/nimble/host/src/*.c)
list(FILTER NIMBLE_HOST_SRCS EXCLUDE REGEX /ble_gatts_lcl\\.c$)
set(NIMBLE_SRCS ${NIMBLE_HOST_SRCS}
  ${NIMBLE}/nimble/host/services/gap/src/ble_svc_gap.c ${NIMBLE}/nimble/host/services/gatt/src/ble_svc_gatt.c
  ${NIMBLE}/nimble/transport/src/transport.c
  ${NIMBLE}/porting/nimble/src/endian.c ${NIMBLE}/porting/nimble/src/mem.c ${NIMBLE}/porting/nimble/src/nimble_port.c
  ${NIMBLE}/porting/nimble/src/os_mbuf.c ${NIMBLE}/porting/nimble/src/os_mempool.c ${NIMBLE}/porting/nimble/src/os_msys.c)
set(MBEDTLS_SRCS)
foreach(f aes bignum bignum_core cipher cipher_wrap cmac constant_time ecdh ecp ecp_curves memory_buffer_alloc
          platform platform_util sha1)
  list(APPEND MBEDTLS_SRCS ${MBEDTLS}/library/${f}.c)
endforeach()
set_source_files_properties(${NIMBLE_SRCS} ${MBEDTLS_SRCS} PROPERTIES COMPILE_OPTIONS -w)
set_source_files_properties(${NIMBLE}/nimble/host/src/ble_gattc.c PROPERTIES COMPILE_DEFINITIONS BT_NPL_LOG_INFO=0)

add_custom_target(gitrev
  COMMAND ${CMAKE_COMMAND} -DOUT=${CMAKE_BINARY_DIR}/gitrev.h -P ${CMAKE_SOURCE_DIR}/cmake/gitrev.cmake
  BYPRODUCTS gitrev.h
  WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

# Homebrew's rustup is keg-only, so its proxies are not always on PATH.
list(APPEND CMAKE_PROGRAM_PATH /opt/homebrew/opt/rustup/bin)
include(FetchContent)
FetchContent_Declare(Corrosion
  URL https://github.com/corrosion-rs/corrosion/archive/refs/tags/v0.6.1.tar.gz
  URL_HASH SHA256=e9e95b1ee2bad52681f347993fb1a5af5cce458c5ce8a2636c9e476e4babf8e3)
FetchContent_MakeAvailable(Corrosion)
