enable_language(ASM)

set(TUSB third_party/tinyusb/src)

set(LDS ld/asteroid.ld.in)
set(RUST_TARGET armv7a-none-eabihf)
if(UI_FAST)
  set(UI_PROFILE fast)
else()
  set(UI_PROFILE release)
endif()
# Rust's own libraries are built for size, which needs unstable flags.
set(UI_CARGO_FLAGS FLAGS -Zbuild-std=core,alloc -Zbuild-std-features=optimize_for_size)
set(UI_ENV RUSTC_BOOTSTRAP=1)
set(UI_RUSTFLAGS -C target-feature=+thumb-mode)
# Only the minnow build sets glyph_bins.
set(UI_CFG --check-cfg cfg\(glyph_bins\))

if(SOC STREQUAL qcom)
  set(CPU cortex-a7)
  set(FPU neon-vfpv4)
  set(SOC_SRCS ${SRCS_qcom})
  set(TUSB_PORT chipidea/ci_hs)
  set(SOC_DEFS TUP_USBIP_CHIPIDEA_HS TUP_DCD_ENDPOINT_MAX=16 HAVE_COMPASS)
elseif(SOC STREQUAL omap3)
  set(CPU cortex-a8)
  set(FPU neon)
  set(SOC_SRCS ${SRCS_omap3})
  set(TUSB_PORT mentor/musb)
  # The Mentor driver keeps its endpoint interrupts in 8 bits.
  set(SOC_DEFS TUP_USBIP_MUSB TUP_USBIP_MUSB_TI TUP_DCD_ENDPOINT_MAX=8)
  # Counts what the UI paints, for the paint line in the log, and lets the console set the glyph
  # positions per pixel.
  set(UI_CFG --cfg paint_counts --cfg glyph_bins --check-cfg cfg\(glyph_bins\))
elseif(SOC STREQUAL bcm23550)
  set(CPU cortex-a7)
  set(FPU neon-vfpv4)
  set(SOC_SRCS ${SRCS_bcm23550})
  set(TUSB_PORT synopsys/dwc2)
  set(SOC_DEFS TUP_USBIP_DWC2 TUP_DCD_ENDPOINT_MAX=8 HAVE_COMPASS)
elseif(SOC STREQUAL exynos3250)
  set(CPU cortex-a7)
  set(FPU neon-vfpv4)
  set(SOC_SRCS ${SRCS_exynos3250})
  set(TUSB_PORT synopsys/dwc2)
  set(SOC_DEFS TUP_USBIP_DWC2 TUP_DCD_ENDPOINT_MAX=8)
elseif(SOC STREQUAL apollo3)
  set(CPU cortex-m4)
  set(FPU fpv4-sp-d16)
  set(SOC_SRCS ${SRCS_apollo3})
  # Only beluga has a magnetometer.
  set(SOC_DEFS HAVE_COMPASS MYNEWT_VAL_BLE_TRANSPORT_ACL_FROM_LL_COUNT=12)
  set(LDS ld/asteroid-m.ld.in)
  set(RUST_TARGET thumbv7em-none-eabihf)
  set(UI_FEATURES mcu)
  set(UI_PROFILE mcu)
  set(UI_CFG --check-cfg cfg\(glyph_bins\) --cfg slint_small_heap --cfg optimize_attribute)
  set(UI_RUSTFLAGS -Zlocation-detail=none -Zfmt-debug=none)
else()
  message(FATAL_ERROR "SOC=${SOC}: qcom, omap3, bcm23550, exynos3250, apollo3, qcc1110, host or sim")
endif()

set(ARCH_FLAGS -mcpu=${CPU} -mthumb -mfloat-abi=hard -mfpu=${FPU})
add_compile_options(${ARCH_FLAGS} -ffreestanding -nostdlib -Os -g -Wall -Wextra -Wno-unused-parameter
                    -ffunction-sections -fdata-sections -fno-common -ffile-prefix-map=${CMAKE_SOURCE_DIR}/=
                    "$<$<COMPILE_LANGUAGE:ASM>:-Wundef;-Werror;-Wa,--fatal-warnings>")
add_link_options(${ARCH_FLAGS})
include_directories(src src/soc/${SOC} ${CMAKE_BINARY_DIR} src/usb ${TUSB} ${TUSB}/portable/${TUSB_PORT} src/bt/port)
add_compile_definitions(${SOC_DEFS})
# The UI is built once per CPU: the A8 has neither the A7's divide nor its fused multiply-add.
set(Rust_CARGO_TARGET ${RUST_TARGET})
include(cmake/common.cmake)

set(FIRMWARE_SRCS ${SRCS} ${SOC_SRCS})
set(WARN -Werror -Wmissing-prototypes -Wshadow -Wstrict-prototypes -Wold-style-definition -Wvla -Wdouble-promotion
         -Wwrite-strings -Wpointer-arith -Wstrict-aliasing=2 -Wundef -Wmissing-variable-declarations
         -Wstack-usage=8192)
set(OWN_C_SRCS ${FIRMWARE_SRCS} src/soc/apollo3/ramtest.c)
list(FILTER OWN_C_SRCS INCLUDE REGEX ^src/.*\\.c$)
set_source_files_properties(${OWN_C_SRCS} PROPERTIES COMPILE_OPTIONS "${WARN}")
if(NOT SOC STREQUAL apollo3)
  set_property(SOURCE src/display/flatmesh.c src/gpu/draw.c src/gpu/paint.c src/gpu/soft.c
                      src/lib/libc.c src/ui/stack.c
               APPEND PROPERTY COMPILE_OPTIONS -O2)
  set_property(SOURCE src/lib/libc.c APPEND PROPERTY COMPILE_OPTIONS -fno-tree-loop-distribute-patterns)
  set_property(SOURCE src/soc/qcom/scm.c APPEND PROPERTY COMPILE_OPTIONS -marm)
endif()

if(C_LTO)
  set(LTO_SRCS ${SRCS} ${NIMBLE_SRCS} ${MBEDTLS_SRCS})
  list(REMOVE_ITEM LTO_SRCS src/lib/libc.c)
  set_property(SOURCE ${LTO_SRCS} APPEND PROPERTY COMPILE_OPTIONS -flto=auto -ffat-lto-objects)
  add_link_options(-flto=auto -Os -ffunction-sections -fdata-sections)
endif()

if(SOC STREQUAL qcom)
  include(ExternalProject)
  set(BG_BUILD_DIR ${CMAKE_BINARY_DIR}/qcc1110)
  ExternalProject_Add(hoki-mcu
    SOURCE_DIR ${CMAKE_SOURCE_DIR}
    BINARY_DIR ${BG_BUILD_DIR}
    PREFIX ${CMAKE_BINARY_DIR}/hoki-mcu
    CMAKE_ARGS -DSOC=qcc1110 -DCMAKE_TOOLCHAIN_FILE=${CMAKE_TOOLCHAIN_FILE}
    BUILD_ALWAYS ON
    BUILD_BYPRODUCTS ${BG_BUILD_DIR}/hoki-mcu.mdt.z ${BG_BUILD_DIR}/hoki-mcu.b02.z
    INSTALL_COMMAND "")
  set_source_files_properties(src/soc/qcom/bg_image.S PROPERTIES
    COMPILE_DEFINITIONS "BG_IMAGE_HEADERS=\"${BG_BUILD_DIR}/hoki-mcu.mdt.z\";BG_IMAGE_CODE=\"${BG_BUILD_DIR}/hoki-mcu.b02.z\""
    OBJECT_DEPENDS "${BG_BUILD_DIR}/hoki-mcu.mdt.z;${BG_BUILD_DIR}/hoki-mcu.b02.z")
endif()

add_library(firmware OBJECT ${FIRMWARE_SRCS} ${NIMBLE_SRCS} ${MBEDTLS_SRCS})

set(config "")
if(TEST)
  string(TOUPPER "${TEST}" test_upper)
  string(APPEND config "#define TEST_${test_upper} 1\n")
endif()
if(ASLEEP_STATS)
  string(APPEND config "#define ASLEEP_STATS 1\n")
endif()
file(CONFIGURE OUTPUT config.h CONTENT "${config}")

add_dependencies(firmware gitrev)

if(UI_FEATURES)
  set(features NO_DEFAULT_FEATURES FEATURES ${UI_FEATURES})
endif()
corrosion_import_crate(MANIFEST_PATH ui/Cargo.toml CRATE_TYPES staticlib NO_STD LOCKED PROFILE ${UI_PROFILE}
                       ${features} ${UI_CARGO_FLAGS})
# Panics name their file: relative to the repository, the crate registry or Rust's own sources.
if(DEFINED ENV{CARGO_HOME})
  set(cargo_home $ENV{CARGO_HOME})
else()
  set(cargo_home $ENV{HOME}/.cargo)
endif()
cmake_path(GET Rust_CARGO_CACHED PARENT_PATH rust_bin)
cmake_path(GET rust_bin PARENT_PATH rust_root)
# The hash in a registry's directory name depends on the version of Cargo, and the directory only exists
# after the first build. Rust uses the last prefix that matches.
file(GLOB registries ${cargo_home}/registry/src/*)
list(TRANSFORM registries REPLACE "(.+)" "--remap-path-prefix=\\1/=")
set(UI_REMAP --remap-path-prefix=${CMAKE_SOURCE_DIR}/=
             --remap-path-prefix=${cargo_home}/registry/src/=
             ${registries}
             --remap-path-prefix=${rust_root}/lib/rustlib/src/rust/=)
set(UI_RUSTFLAGS -C target-cpu=${CPU} ${UI_CFG} ${UI_RUSTFLAGS} ${UI_REMAP})
corrosion_add_target_rustflags(asteroid_ui ${UI_RUSTFLAGS})
list(JOIN UI_RUSTFLAGS " " ui_rustflags)
if(UI_ENV)
  corrosion_set_env_vars(asteroid_ui ${UI_ENV})
endif()
# Unset, the Cortex-M build leaves out its default parts; -DUI_LEAVE_OUT= leaves out none.
if(DEFINED UI_LEAVE_OUT)
  set(ui_leave_out UI_LEAVE_OUT=${UI_LEAVE_OUT})
  corrosion_set_env_vars(asteroid_ui ${ui_leave_out})
endif()
set(UI_BUILD_DIR ${CMAKE_BINARY_DIR}/ui-build CACHE PATH
    "Cargo's build-dir for the UI: builds with the same CPU and UI flags share theirs")
string(SHA1 ui_key "${ui_rustflags};${ui_leave_out}")
string(SUBSTRING ${ui_key} 0 8 ui_key)
corrosion_set_env_vars(asteroid_ui CARGO_BUILD_BUILD_DIR=${UI_BUILD_DIR}/${CPU}-${ui_key})

add_custom_command(OUTPUT asteroid.ld
  COMMAND ${CMAKE_C_COMPILER} -E -P -x c -DLINKER_SCRIPT -I${CMAKE_SOURCE_DIR}/src/soc/${SOC}
          ${CMAKE_SOURCE_DIR}/${LDS} -o asteroid.ld
  DEPENDS ${LDS} src/soc/${SOC}/memmap.h
  VERBATIM)

set(LINK_FLAGS -nostdlib -Wl,--gc-sections -Wl,--build-id=none -Wl,--no-warn-rwx-segments -Wl,-z,noexecstack
               -Wl,--fatal-warnings)
add_executable(asteroid ${CMAKE_BINARY_DIR}/asteroid.ld)
set_target_properties(asteroid PROPERTIES SUFFIX .elf LINK_DEPENDS ${CMAKE_BINARY_DIR}/asteroid.ld)
target_link_options(asteroid PRIVATE ${LINK_FLAGS} -Wl,-T,${CMAKE_BINARY_DIR}/asteroid.ld)
if(SOC STREQUAL apollo3)
  target_link_options(asteroid PRIVATE -Wl,-Map,${CMAKE_BINARY_DIR}/asteroid.map)
endif()
target_link_libraries(asteroid PRIVATE firmware gcc asteroid_ui-static gcc)
add_custom_command(TARGET asteroid POST_BUILD COMMAND ${CMAKE_SIZE} asteroid.elf VERBATIM)

add_custom_command(OUTPUT asteroid.bin
  COMMAND ${CMAKE_OBJCOPY} -O binary asteroid.elf asteroid.bin
  DEPENDS asteroid
  VERBATIM)

# The SRAM test image for `mcu ramrun`.
if(SOC STREQUAL apollo3)
  add_custom_command(OUTPUT ramtest.ld
    COMMAND ${CMAKE_C_COMPILER} -E -P -x c -DLINKER_SCRIPT -I${CMAKE_SOURCE_DIR}/src/soc/${SOC}
            ${CMAKE_SOURCE_DIR}/ld/asteroid-ram.ld.in -o ramtest.ld
    DEPENDS ld/asteroid-ram.ld.in src/soc/${SOC}/memmap.h
    VERBATIM)
  add_executable(ramtest EXCLUDE_FROM_ALL ${CMAKE_BINARY_DIR}/ramtest.ld
    "$<FILTER:$<TARGET_OBJECTS:firmware>,EXCLUDE,/src/(main|soc/apollo3/flash)\\.c\\.obj$>"
    src/soc/apollo3/ramtest.c)
  add_dependencies(ramtest gitrev)
  set_target_properties(ramtest PROPERTIES SUFFIX .elf LINK_DEPENDS ${CMAKE_BINARY_DIR}/ramtest.ld)
  target_link_options(ramtest PRIVATE ${LINK_FLAGS} -Wl,-T,${CMAKE_BINARY_DIR}/ramtest.ld)
  target_link_libraries(ramtest PRIVATE gcc asteroid_ui-static gcc)
  add_custom_command(TARGET ramtest POST_BUILD COMMAND ${CMAKE_SIZE} ramtest.elf VERBATIM)
  add_custom_command(OUTPUT ramtest.bin
    COMMAND ${CMAKE_OBJCOPY} -O binary ramtest.elf ramtest.bin
    DEPENDS ramtest
    VERBATIM)
  add_custom_target(ramtest-bin DEPENDS ramtest.bin)
  add_custom_target(image ALL DEPENDS ${B}/asteroid.bin)

  # The UI under Unicorn: the heap's peak per screen on the watch's own 32-bit build, and its screens
  # as PNG files in ui-emu/. UI_EMU_PROFILE=SCREEN,... counts the flash cache at the firmware's
  # addresses.
  set(UI_EMU_HEAP 131072 CACHE STRING "The heap of ui-emu in bytes")
  set(UI_EMU_SIZE 402x476 CACHE STRING "The screen of ui-emu, WIDTHxHEIGHT")
  set(UI_EMU_PROFILE "" CACHE STRING "The screens ui-emu profiles, SCREEN,...")
  string(REPLACE x ";" ui_emu_size ${UI_EMU_SIZE})
  list(GET ui_emu_size 0 ui_emu_w)
  list(GET ui_emu_size 1 ui_emu_h)
  add_executable(ui-emu-elf EXCLUDE_FROM_ALL tools/ui-mcu/host.c src/ui/stack.c src/display/flatmesh_mcu.c)
  set_source_files_properties(tools/ui-mcu/host.c PROPERTIES
    COMPILE_DEFINITIONS "W=${ui_emu_w};H=${ui_emu_h}")
  set_target_properties(ui-emu-elf PROPERTIES OUTPUT_NAME ui-emu SUFFIX .elf
                        LINK_DEPENDS ${CMAKE_SOURCE_DIR}/tools/ui-mcu/emu.ld)
  target_link_options(ui-emu-elf PRIVATE -nostdlib -Wl,--gc-sections -Wl,--no-warn-rwx-segments
                      -Wl,-z,noexecstack -Wl,-T,${CMAKE_SOURCE_DIR}/tools/ui-mcu/emu.ld)
  target_link_libraries(ui-emu-elf PRIVATE asteroid_ui-static gcc)
  if(UI_EMU_PROFILE)
    set(ui_emu_profile --profile ${UI_EMU_PROFILE} --layout $<TARGET_FILE:asteroid>)
  endif()
  add_custom_target(ui-emu
    COMMAND ${PYTHON} ${CMAKE_SOURCE_DIR}/tools/ui-mcu/emu.py $<TARGET_FILE:ui-emu-elf> ${UI_EMU_HEAP}
            ui-emu ${UI_EMU_SIZE} ${ui_emu_profile}
    USES_TERMINAL
    VERBATIM)
  add_dependencies(ui-emu ui-emu-elf)
endif()

if(UI_FEATURES)
  set(clippy_features --no-default-features --features ${UI_FEATURES})
endif()
add_custom_target(clippy
  COMMAND ${CMAKE_COMMAND} -E env "RUSTFLAGS=${ui_rustflags}" ${UI_ENV} ${ui_leave_out}
          ${Rust_CARGO_CACHED} clippy --no-deps --locked --profile ${UI_PROFILE} --target ${RUST_TARGET}
          --target-dir ${CMAKE_BINARY_DIR}/clippy ${clippy_features}
          -- -D warnings
  WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}/ui
  USES_TERMINAL
  VERBATIM)

# What the update command expects of an image: the load addresses must match mkbootimg's below.
set(BOOT_KERNEL_ADDR 0x00008000)
set(BOOT_RAMDISK_ADDR 0x02000000)
set(BOOT_SECOND_ADDR 0)
set(BOOT_TAGS_ADDR 0x01e00000)
set(BOOT_KERNEL_MAX 0)
set(BOOT_ZERO_PAGE 0)
if(SOC STREQUAL bcm23550)
  set(BOOT_KERNEL_ADDR 0x82008000)
  set(BOOT_RAMDISK_ADDR 0x83000000)
  set(BOOT_SECOND_ADDR 0x85f00000)
  set(BOOT_TAGS_ADDR 0x82000100)
  set(BOOT_KERNEL_MAX 0xff8000)
  set(BOOT_ZERO_PAGE 1)
elseif(SOC STREQUAL exynos3250)
  set(BOOT_KERNEL_ADDR 0x10008000)
  set(BOOT_KERNEL_MAX 0x4000000)
endif()
set_source_files_properties(src/storage/update.c PROPERTIES COMPILE_DEFINITIONS
  "BOOT_KERNEL_ADDR=${BOOT_KERNEL_ADDR};BOOT_RAMDISK_ADDR=${BOOT_RAMDISK_ADDR};BOOT_SECOND_ADDR=${BOOT_SECOND_ADDR};BOOT_TAGS_ADDR=${BOOT_TAGS_ADDR};BOOT_KERNEL_MAX=${BOOT_KERNEL_MAX};BOOT_ZERO_PAGE=${BOOT_ZERO_PAGE}")

# An image for one watch, with its tree behind the firmware and an empty ramdisk. The other arguments
# go to mkbootimg.
function(boot_image watch)
  add_custom_command(OUTPUT asteroid-tree.bin
    COMMAND ${PYTHON} ${CMAKE_SOURCE_DIR}/tools/appenddtb.py -o asteroid-tree.bin asteroid.bin ${watch}.dtb
    DEPENDS ${B}/asteroid.bin ${B}/${watch}.dtb tools/appenddtb.py
    VERBATIM)
  add_custom_command(OUTPUT ramdisk.bin
    COMMAND dd if=/dev/zero of=ramdisk.bin bs=512 count=1 status=none
    VERBATIM)
  add_custom_command(OUTPUT asteroid.img
    COMMAND ${PYTHON} ${CMAKE_SOURCE_DIR}/tools/mkbootimg.py --kernel asteroid-tree.bin --ramdisk ramdisk.bin
            --cmdline androidboot.hardware=${watch} ${ARGN} -o asteroid.img
    DEPENDS ${B}/asteroid-tree.bin ${B}/ramdisk.bin tools/mkbootimg.py
    VERBATIM)
  add_custom_target(image ALL DEPENDS ${B}/asteroid.img)
endfunction()

if(SOC STREQUAL qcom)
  # One image for every watch. Bootloaders that read the table use it, and ignore what follows the
  # firmware. smelt's own images have no table and the tree behind the kernel, so that is there
  # too, in case its bootloader only looks there. catfish's bootloader takes the tree from there
  # and dies on smelt's, so catfish's goes first, and swift's, narwhal's, sawfish's, beluga's
  # and hoki's, whose bootloaders are of the same kind, before smelt's too. beluga's only reads trees
  # from there.
  set(APPENDED_TREES catfish.dtb swift.dtb narwhal.dtb sawfish.dtb beluga.dtb hoki.dtb smelt.dtb)
  list(TRANSFORM APPENDED_TREES PREPEND ${B}/ OUTPUT_VARIABLE appended_deps)
  add_custom_command(OUTPUT asteroid-tree.bin
    COMMAND ${PYTHON} ${CMAKE_SOURCE_DIR}/tools/appenddtb.py -o asteroid-tree.bin asteroid.bin ${APPENDED_TREES}
    DEPENDS ${B}/asteroid.bin ${appended_deps} tools/appenddtb.py
    VERBATIM)
  add_custom_command(OUTPUT asteroid.img
    COMMAND ${PYTHON} ${CMAKE_SOURCE_DIR}/tools/mkbootimg.py --kernel asteroid-tree.bin --dt qcdt.img
            --cmdline asteroid -o asteroid.img
    DEPENDS ${B}/asteroid-tree.bin ${B}/qcdt.img tools/mkbootimg.py
    VERBATIM)
  add_custom_target(image ALL DEPENDS ${B}/asteroid.img)
elseif(SOC STREQUAL omap3)
  # The bootloader takes its tree from behind the image, as it does with the vendor's kernels, and
  # picks it by the hardware revision the tree names. Its own images all have a ramdisk, so this
  # one has one too, with nothing in it.
  boot_image(minnow)
elseif(SOC STREQUAL bcm23550)
  # u-boot's fastboot boot requires the appended tree at kernel + *(u32 *)(kernel + 0x2c) and
  # loads boot's tree to second_addr before polling USB; 0x85f00000 matches stock.
  boot_image(tetra --kernel-addr 0x82008000 --ramdisk-addr 0x83000000 --second-addr 0x85f00000
             --tags-addr 0x82000100 --empty-page)
elseif(SOC STREQUAL exynos3250)
  # With this load address, u-boot runs the kernel in place.
  add_custom_command(OUTPUT asteroid.img
    COMMAND ${PYTHON} ${CMAKE_SOURCE_DIR}/tools/mkbootimg.py --kernel asteroid.bin --kernel-addr 0x10008000
            --cmdline asteroid --max-size 8388608 -o asteroid.img
    DEPENDS ${B}/asteroid.bin tools/mkbootimg.py
    VERBATIM)
  add_custom_target(image ALL DEPENDS ${B}/asteroid.img)
endif()
