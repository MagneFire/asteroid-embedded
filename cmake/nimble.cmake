set(NIMBLE third_party/nimble)
set(MBEDTLS third_party/mbedtls)
set(NIMBLE_INCLUDES
  ${NIMBLE}/nimble/include ${NIMBLE}/nimble/host/include ${NIMBLE}/nimble/host/services/gap/include
  ${NIMBLE}/nimble/host/services/gatt/include ${NIMBLE}/nimble/transport/include ${NIMBLE}/porting/nimble/include
  ${MBEDTLS}/include)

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
