# libFuzzer targets for the parsers of untrusted input, built with -DENABLE_FUZZ=ON (just fuzz).
# Apple's clang ships without libFuzzer; such a compiler gets a driver that replays the files named
# on the command line, so the harnesses still build and can be run over a corpus.
include(CheckCSourceCompiles)
set(CMAKE_REQUIRED_FLAGS -fsanitize=fuzzer)
check_c_source_compiles("#include <stddef.h>\n#include <stdint.h>\nint LLVMFuzzerTestOneInput(const uint8_t *d, size_t n) { return 0; }" HAVE_LIBFUZZER)
unset(CMAKE_REQUIRED_FLAGS)
if(NOT HAVE_LIBFUZZER)
  message(WARNING "${CMAKE_C_COMPILER} has no libFuzzer: the fuzz targets replay files instead of fuzzing")
endif()

function(fuzz_target name)
  cmake_parse_arguments(T "" "" "SOURCES" ${ARGN})
  add_executable(fuzz_${name} tests/fuzz/fuzz_${name}.c ${T_SOURCES})
  target_include_directories(fuzz_${name} PRIVATE src src/soc/qcom tests tests/fuzz)
  target_compile_options(fuzz_${name} PRIVATE -fno-builtin -include ${CMAKE_SOURCE_DIR}/tests/host.h)
  target_link_libraries(fuzz_${name} PRIVATE host_stubs m)
  if(HAVE_LIBFUZZER)
    target_compile_options(fuzz_${name} PRIVATE -fsanitize=fuzzer-no-link)
    target_link_options(fuzz_${name} PRIVATE -fsanitize=fuzzer)
  else()
    target_sources(fuzz_${name} PRIVATE tests/fuzz/standalone.c)
  endif()
  add_dependencies(fuzz fuzz_${name})
endfunction()

add_custom_target(fuzz)
fuzz_target(notify SOURCES src/notify/notify.c src/lib/utf8.c)
fuzz_target(weather SOURCES src/weather/weather.c src/lib/utf8.c)
fuzz_target(fdt SOURCES src/lib/fdt.c)
fuzz_target(inflate SOURCES src/lib/inflate.c)
fuzz_target(delta SOURCES src/lib/delta.c src/lib/inflate.c)
fuzz_target(adb SOURCES src/usb/adb.c src/usb/ramfs.c src/reboot_target.c)
fuzz_target(ext4 SOURCES src/storage/ext4.c)
fuzz_target(squashfs SOURCES src/storage/squashfs.c src/lib/inflate.c src/lib/lz4.c)
fuzz_target(fat SOURCES src/storage/fat.c)
fuzz_target(sony_ta SOURCES src/storage/sony_ta.c src/lib/inflate.c)

# Seed corpora next to the binaries, from the committed seeds, the images the host tests build and
# FAT volumes from mtools when it is installed.
find_program(MFORMAT mformat)
set(seeds ${CMAKE_BINARY_DIR}/seeds)
file(COPY tests/fuzz/seeds/ DESTINATION ${seeds})
set(seed_cmds
  COMMAND ${CMAKE_COMMAND} -E make_directory ${seeds}/ext4 ${seeds}/squashfs ${seeds}/fdt ${seeds}/fat
  COMMAND ${CMAKE_COMMAND} -E copy ${B}/small.ext4 ${B}/small.ext2 ${seeds}/ext4
  COMMAND ${CMAKE_COMMAND} -E copy ${CMAKE_SOURCE_DIR}/tests/data/small.squashfs ${seeds}/squashfs
  COMMAND ${CMAKE_COMMAND} -E copy ${B}/smelt.dtb ${B}/bootargs.dtb ${B}/beluga.dtb ${seeds}/fdt)
if(MFORMAT)
  list(APPEND seed_cmds COMMAND ${CMAKE_COMMAND} -E rm -f ${seeds}/fat/fat12 ${seeds}/fat/fat32
       COMMAND ${MFORMAT} -C -f 360 -i ${seeds}/fat/fat12 ::
       COMMAND ${MFORMAT} -C -F -h 2 -t 16 -s 64 -i ${seeds}/fat/fat32 ::)
endif()
add_custom_target(fuzz-seeds ${seed_cmds} DEPENDS test-data VERBATIM)
add_dependencies(fuzz fuzz-seeds)
