enable_language(ASM)

set(ARCH_FLAGS -mcpu=cortex-m0 -mthumb -mfloat-abi=soft)
add_compile_options(${ARCH_FLAGS} -ffreestanding -nostdlib -Os -g -Wall -Wextra -Wno-unused-parameter
                    -ffunction-sections -fdata-sections -fno-common -ffile-prefix-map=${CMAKE_SOURCE_DIR}/=
                    "$<$<COMPILE_LANGUAGE:ASM>:-Wundef;-Werror;-Wa,--fatal-warnings>")
include_directories(src src/soc/${SOC})

set(WARN -Werror -Wmissing-prototypes -Wshadow -Wstrict-prototypes -Wold-style-definition -Wvla -Wdouble-promotion
         -Wwrite-strings -Wpointer-arith -Wstrict-aliasing=2 -Wundef -Wmissing-variable-declarations
         -Wstack-usage=1024)
set(OWN_C_SRCS ${SRCS_qcc1110})
list(FILTER OWN_C_SRCS INCLUDE REGEX \\.c$)
set_source_files_properties(${OWN_C_SRCS} PROPERTIES COMPILE_OPTIONS "${WARN}")
set_property(SOURCE src/lib/libc.c APPEND PROPERTY COMPILE_OPTIONS -fno-tree-loop-distribute-patterns)

add_custom_command(OUTPUT asteroid.ld
  COMMAND ${CMAKE_C_COMPILER} -E -P -x c -DLINKER_SCRIPT -I${CMAKE_SOURCE_DIR}/src/soc/${SOC}
          ${CMAKE_SOURCE_DIR}/ld/qcc1110.ld.in -o asteroid.ld
  DEPENDS ld/qcc1110.ld.in src/soc/${SOC}/memmap.h
  VERBATIM)
add_executable(asteroid ${SRCS_qcc1110} ${CMAKE_BINARY_DIR}/asteroid.ld)
set_target_properties(asteroid PROPERTIES SUFFIX .elf LINK_DEPENDS ${CMAKE_BINARY_DIR}/asteroid.ld)
# The loader wants the file as small as the image, so no page alignment.
target_link_options(asteroid PRIVATE ${ARCH_FLAGS} -nostdlib -Wl,--gc-sections -Wl,--build-id=none
                    -Wl,--fatal-warnings -Wl,-z,max-page-size=4 -Wl,-z,common-page-size=4 -Wl,-z,noexecstack
                    -Wl,-Map,${CMAKE_BINARY_DIR}/asteroid.map -Wl,-T,${CMAKE_BINARY_DIR}/asteroid.ld)
target_link_libraries(asteroid PRIVATE gcc)
add_custom_command(TARGET asteroid POST_BUILD COMMAND ${CMAKE_SIZE} asteroid.elf VERBATIM)

# The two files the AP's firmware has in it, compressed. The certificates are only for the format: the
# loader checks the hashes, so each build directory makes its own.
find_program(OPENSSL openssl REQUIRED)
add_custom_command(OUTPUT hoki-mcu.mdt hoki-mcu.b02 hoki-mcu.mdt.z hoki-mcu.b02.z
  COMMAND ${CMAKE_OBJCOPY} --strip-all asteroid.elf hoki-mcu.elf
  COMMAND ${PYTHON} ${CMAKE_SOURCE_DIR}/tools/pack_qcc1110.py hoki-mcu.elf hoki-mcu --keys keys --openssl ${OPENSSL}
  DEPENDS asteroid tools/pack_qcc1110.py
  VERBATIM)
add_custom_target(image ALL DEPENDS ${CMAKE_BINARY_DIR}/hoki-mcu.mdt)
