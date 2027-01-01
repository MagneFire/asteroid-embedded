enable_testing()

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_EXTENSIONS ON)
set(SANITIZE -fsanitize=address,undefined -fno-sanitize-recover=all)
# glibc marks memcpy and memcmp nonnull even for a length of 0, which the firmware and its tests
# pass.
add_compile_options(-g -O1 ${HOST_FLAGS} ${SANITIZE} -fno-sanitize=nonnull-attribute)
add_link_options(${SANITIZE})
add_compile_definitions(HOST_TEST)

add_library(host_stubs STATIC tests/host_stubs.c tests/host_mmio.c src/lib/delay.c)
target_include_directories(host_stubs PRIVATE src src/soc/qcom)

# BUILTINS keeps the compiler's builtins, MMIO fakes registers with tests/host_mmio.h, NO_HOST_H
# includes neither.
function(host_test name)
  cmake_parse_arguments(T "BUILTINS;MMIO;NO_HOST_H" "SOC" "SOURCES;OPTIONS;ARGS;LIBS" ${ARGN})
  if(NOT T_SOC)
    set(T_SOC qcom)
  endif()
  if(T_MMIO)
    list(APPEND T_SOURCES src/lib/reg.c)
  endif()
  add_executable(${name}_test tests/${name}_test.c ${T_SOURCES})
  target_include_directories(${name}_test PRIVATE src src/soc/${T_SOC} tests)
  if(NOT T_BUILTINS)
    target_compile_options(${name}_test PRIVATE -fno-builtin)
  endif()
  if(T_MMIO)
    target_compile_options(${name}_test PRIVATE -include ${CMAKE_SOURCE_DIR}/tests/host_mmio.h)
  elseif(NOT T_NO_HOST_H)
    target_compile_options(${name}_test PRIVATE -include ${CMAKE_SOURCE_DIR}/tests/host.h)
  endif()
  target_compile_options(${name}_test PRIVATE ${T_OPTIONS})
  if(T_NO_HOST_H)
    target_link_libraries(${name}_test PRIVATE ${T_LIBS} m)
  else()
    target_link_libraries(${name}_test PRIVATE ${T_LIBS} host_stubs m)
  endif()
  add_test(NAME ${name} COMMAND ${name}_test ${T_ARGS} WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
endfunction()

add_library(host_common OBJECT
  tests/stubs.c src/console/console.c src/console/cmd_system.c src/console/cmd_display.c
  src/console/cmd_power.c src/console/cmd_hw.c src/console/cmd_bt.c src/console/cmd_app.c
  src/storage/storage_cmd.c src/sensors/hub_cmd.c src/soc/qcom/console.c src/usb/adb.c src/usb/ramfs.c src/lib/fmt.c src/clockapps.c src/alarm.c src/reboot_target.c
  src/ui/stack.c src/calc.c src/game.c src/agenda.c src/sensors/orient.c src/ui/rotation.c src/handpose.c
  src/input/crown_steps.c src/lib/utf8.c)
target_include_directories(host_common PRIVATE src src/soc/qcom tests)
target_compile_options(host_common PRIVATE -fno-builtin -include ${CMAKE_SOURCE_DIR}/tests/host.h)
foreach(t console fmt clockapps calc game agenda rotation stack adb handpose crown_steps)
  host_test(${t} LIBS host_common)
endforeach()

host_test(parser BUILTINS
  SOURCES src/notify/notify.c src/weather/weather.c src/media/media.c src/lib/utf8.c src/storage/kv.c
          src/storage/ext4.c src/lib/crc32.c
  ARGS ${B}/small.ext4 ${B}/small.ext2)
host_test(actions SOURCES src/actions.c src/civil.c src/reboot_target.c OPTIONS -DSOC_RESET_WATCH)
host_test(settings SOURCES src/settings.c)
host_test(power SOURCES src/power_policy.c)
host_test(sensors SOURCES src/board/drivers.c src/input/stroke.c src/sensors/wants.c src/sensors/service.c)
host_test(wants SOURCES src/sensors/wants.c)
host_test(brightness SOURCES src/brightness_policy.c src/display/backlight_lm3535.c)
host_test(off_wrist SOURCES src/off_wrist.c)
host_test(note_list SOURCES src/ui/note_list.c)
host_test(delay)
host_test(sched SOURCES src/sched.c)
host_test(events SOURCES src/events.c)
host_test(crashlog SOC apollo3 SOURCES src/lib/ramoops.c src/lib/crc32.c)
host_test(steps SOURCES src/sensors/steps.c src/fitness.c)
host_test(floors SOURCES src/sensors/floors.c)
host_test(stm32_hub SOURCES src/sensors/hub_stm32.c src/sensors/floors.c)
host_test(workout SOURCES src/workout.c)
host_test(hr_accept SOURCES src/sensors/hr_accept.c)
host_test(hrlog SOURCES src/hrlog.c)
host_test(gauge SOURCES src/soc/max17050.c src/soc/charge_policy.c)
host_test(mp2661 SOURCES src/soc/mp2661.c)
host_test(smb231 SOURCES src/soc/charge_policy.c src/lib/fmt.c)
host_test(backlight)
host_test(display_supply MMIO)
host_test(haptics_supply MMIO)
host_test(hub_em7180 SOC bcm23550 BUILTINS SOURCES src/lib/crc32.c src/lib/inflate.c)
host_test(hub_m4 BUILTINS SOURCES src/sensors/m4_proto.c)
host_test(haptics_pm660 BUILTINS SOURCES src/sched.c)
host_test(qcom_reboot MMIO SOURCES src/reboot_target.c)
host_test(mxt BUILTINS SOURCES src/input/mxt.c)
host_test(fts BUILTINS SOURCES src/input/fts.c)
host_test(stc3117 SOURCES src/soc/stc3117.c)
host_test(bq27421 SOURCES src/soc/bq27421.c)
# uart_dm.c is included by the test itself.
host_test(qcom_uart MMIO)
host_test(smem BUILTINS SOURCES src/soc/qcom/smem_find.c)
host_test(mdt BUILTINS SOURCES src/soc/qcom/mdt.c)
host_test(smd BUILTINS SOURCES src/soc/qcom/smd.c)
host_test(wcnss_msg BUILTINS SOURCES src/soc/qcom/wcnss_msg.c)
host_test(sop716 SOURCES src/display/hands_sop716.c src/civil.c)
host_test(hx852x BUILTINS SOURCES src/input/hx852x.c)
host_test(raydium BUILTINS SOURCES src/input/raydium.c)
host_test(mms128s BUILTINS SOURCES src/input/mms128s.c src/input/mms128s_config.c)
host_test(touch_mms128s SOC exynos3250 BUILTINS SOURCES src/input/mms128s.c src/input/mms128s_config.c src/sched.c)
host_test(m4 BUILTINS SOURCES src/sensors/m4_proto.c)
host_test(nanohub BUILTINS SOURCES src/sensors/nanohub_proto.c src/lib/crc32.c)
host_test(xpro BUILTINS SOURCES src/sensors/xpro_proto.c)
host_test(xpro_hub BUILTINS SOURCES src/sensors/hub_xpro.c src/sensors/xpro_proto.c src/sensors/fusion.c)
host_test(al3320 BUILTINS)
host_test(ltr308 BUILTINS SOURCES src/sensors/ltr308.c)
host_test(crown_pat9126 BUILTINS)
host_test(tsl2584 BUILTINS SOURCES src/sensors/tsl2584.c)
host_test(tsl258x SOURCES src/sensors/tsl258x.c)
host_test(sx932x)
host_test(pah8001)
host_test(pah8011)
host_test(auto_brightness BUILTINS SOURCES src/sensors/auto_brightness.c)
host_test(ramoops BUILTINS SOURCES src/lib/ramoops.c)
host_test(utf8 SOURCES src/lib/utf8.c)
host_test(emmc SOURCES src/storage/emmc.c src/storage/store.c src/lib/fmt.c src/lib/crc32.c)
# For the boot image's id.
add_library(host_sha1 STATIC third_party/mbedtls/library/sha1.c third_party/mbedtls/library/platform_util.c
  third_party/mbedtls/library/platform.c)
target_include_directories(host_sha1 SYSTEM PUBLIC third_party/mbedtls/include src/bt/port)
target_compile_definitions(host_sha1 PUBLIC MBEDTLS_CONFIG_FILE="bt_mbedtls_config.h")
set_target_properties(host_sha1 PROPERTIES COMPILE_OPTIONS -w)
host_test(update BUILTINS
  SOURCES src/storage/update.c src/storage/bootimg.c src/storage/emmc.c src/lib/fdt.c src/lib/fmt.c src/lib/crc32.c
  OPTIONS -DBOOT_KERNEL_ADDR=0x8000 -DBOOT_RAMDISK_ADDR=0x2000000 -DBOOT_SECOND_ADDR=0 -DBOOT_TAGS_ADDR=0x1e00000
          -DBOOT_KERNEL_MAX=0 -DBOOT_ZERO_PAGE=0
  LIBS host_sha1
  ARGS ${B}/update.img ${B}/update-other.img)
host_test(delta BUILTINS SOURCES src/lib/delta.c OPTIONS -D_GNU_SOURCE)
host_test(squashfs BUILTINS SOURCES src/storage/squashfs.c src/lib/inflate.c src/lib/lz4.c OPTIONS -D_GNU_SOURCE)
host_test(fat BUILTINS SOURCES src/storage/fat.c)
host_test(firmware)
host_test(soft SOURCES src/gpu/soft.c)
host_test(soft_compose SOURCES src/gpu/soft_compose.c src/gpu/soft.c)
host_test(sgx_compose SOURCES src/gpu/sgx_compose.c src/gpu/soft.c)
host_test(qcom_compose SOURCES src/gpu/soft.c)
host_test(sgx_image SOURCES src/gpu/sgx_image.c src/lib/crc32.c)
host_test(sgx_draw SOURCES src/gpu/sgx_draw.c src/gpu/sgx_scene_data.c src/gpu/sgx_image.c
          src/lib/crc32.c)
# sgx.c drives registers, which the test fakes, and needs the OMAP3 map.
host_test(sgx SOC omap3 MMIO SOURCES src/gpu/sgx.c src/gpu/sgx_image.c src/lib/crc32.c)
host_test(sgx_stack
  SOURCES src/gpu/sgx_compose.c src/gpu/soft.c src/gpu/sgx_draw.c src/gpu/sgx_scene_data.c src/gpu/sgx_image.c
          src/lib/crc32.c)
host_test(sgx_paint SOURCES tests/sgx_paint_heap.c src/gpu/soft.c)
# In the order that board_test.c takes them.
set(BOARD_TREES smelt sturgeon dory catfish swift lenok narwhal sawfish bootargs ray firefish bootargs_ray beluga
  bootargs-beluga panel-beluga memory memory-32 hoki)
list(TRANSFORM BOARD_TREES REPLACE "(.+)" "${B}/\\1.dtb")
host_test(board SOURCES src/board/detect.c ${QCOM_BOARD_SRCS} src/sensors/m4_proto.c src/lib/fdt.c
  src/input/tma525_proto.c
  ARGS ${BOARD_TREES})
host_test(gic SOC exynos3250 MMIO SOURCES src/soc/gic.c)
host_test(psci MMIO)
host_test(qseecom MMIO SOURCES src/soc/qcom/smccc.c src/soc/qcom/qseecom.c src/soc/qcom/mdt.c)
host_test(bgcom)
host_test(bg_proto SOURCES src/sensors/bg_proto.c)
host_test(hub_bg BUILTINS SOURCES src/sensors/bg_proto.c src/sensors/compass.c src/sensors/fusion.c)
host_test(bg_spis SOC qcc1110 MMIO)
host_test(bg_power SOC qcc1110 MMIO)
host_test(bg_timer SOC qcc1110 MMIO)
host_test(bg_main SOC qcc1110 BUILTINS SOURCES src/sensors/bg_proto.c)
host_test(bg_motion SOC qcc1110 BUILTINS
  SOURCES src/sensors/pedometer.c src/sensors/raise.c src/soc/qcc1110/bmi26x.c)
host_test(rpm MMIO SOURCES src/soc/qcom/chip.c)
host_test(spm MMIO SOURCES src/soc/qcom/chip.c)
host_test(bleif SOURCES src/bt/bleif_proto.c src/bt/apollo3_ble_patch.c)
host_test(bt_adv SOURCES src/bt/adv.c)
# gatt.c, gatt_console.c and gatt_file.c are included by the tests themselves.
host_test(bt_gatt)
host_test(bt_console LIBS host_common)
include(cmake/nimble.cmake)
host_test(bt_file SOURCES src/usb/ramfs.c src/lib/crc32.c src/lib/inflate.c src/lib/delta.c ${NIMBLE}/porting/nimble/src/endian.c)
# NimBLE aligns its memory pools to 4 bytes, which UBSan refuses on a 64-bit host.
add_library(host_nimble STATIC ${NIMBLE_SRCS} ${MBEDTLS_SRCS})
target_compile_options(host_nimble PRIVATE -fno-sanitize=alignment)
target_include_directories(host_nimble PRIVATE src src/soc/sim src/bt/port)
target_include_directories(host_nimble SYSTEM PRIVATE ${NIMBLE_INCLUDES})
target_compile_definitions(host_nimble PRIVATE MBEDTLS_CONFIG_FILE="bt_mbedtls_config.h")
host_test(bt_host SOC sim SOURCES src/bt/host.c src/bt/hci.c src/bt/transport.c src/bt/npl.c src/bt/adv.c
  OPTIONS -fno-sanitize=alignment LIBS host_nimble)
foreach(t bt_gatt bt_console bt_file bt_host)
  target_include_directories(${t}_test PRIVATE src/bt/port)
  target_include_directories(${t}_test SYSTEM PRIVATE ${NIMBLE_INCLUDES})
  target_compile_definitions(${t}_test PRIVATE MBEDTLS_CONFIG_FILE="bt_mbedtls_config.h")
endforeach()
host_test(bcm SOC exynos3250 SOURCES src/bt/bcm.c src/sched.c OPTIONS -Wno-constant-logical-operand)
host_test(qca_bt SOURCES src/bt/qca.c src/bt/hci.c)
host_test(uart_dm MMIO SOURCES src/soc/qcom/uart_dm.c src/soc/qcom/chip.c)
host_test(hr SOURCES src/sensors/hr.c)
host_test(raise SOURCES src/sensors/raise.c)
host_test(pedometer SOURCES src/sensors/pedometer.c)
host_test(bmp280 SOURCES src/sensors/bmp280.c)
host_test(icm40604 SOURCES src/sensors/hub_icm40604.c src/sensors/pedometer.c)
host_test(compass SOURCES src/sensors/compass.c)
host_test(fusion SOURCES src/sensors/fusion.c)
host_test(sensor_power SOC apollo3 SOURCES src/sensors/ak09918.c src/sensors/hub_lsm6dso.c)
host_test(flatmesh_mcu SOURCES src/display/flatmesh_mcu.c OPTIONS -Wno-unknown-pragmas)
host_test(compass_app SOURCES src/compass_app.c src/sensors/compass.c src/sensors/fusion.c)
host_test(companion SOC apollo3
  SOURCES src/companion/wire.c src/companion/proto.c src/companion/link.c src/companion/companion.c
          src/companion/sensors.c src/sensors/compass.c src/sensors/fusion.c src/input/haptics.c
          src/input/haptics_aw8624.c)
host_test(snshub_proto BUILTINS SOURCES src/companion/wire.c src/companion/proto.c)
host_test(snshub BUILTINS SOURCES src/sensors/hub_snshub.c src/companion/wire.c src/companion/proto.c)
host_test(apollo3_timer SOC apollo3 MMIO SOURCES src/soc/apollo3/timer.c)
host_test(apollo3_sleep SOC apollo3 MMIO SOURCES src/soc/apollo3/sleep.c src/soc/apollo3/gpio.c src/sched.c)
host_test(apollo3_fault SOC apollo3 MMIO SOURCES src/storage/kv.c src/lib/crc32.c)
host_test(apollo3_iom SOC apollo3 MMIO SOURCES src/soc/apollo3/iom.c)
host_test(swdwake SOC apollo3 MMIO SOURCES src/soc/apollo3/swdwake.c src/sched.c)
host_test(tma525 SOURCES src/input/tma525_proto.c)
host_test(stroke SOURCES src/input/stroke.c)
host_test(beluga_mcu_detect SOC apollo3
  SOURCES src/soc/apollo3/detect.c src/board/touch_size.c src/display/rm69090_id.c src/input/tma525_proto.c)
# detect.c and display_rm69090.c are included by the test itself.
host_test(beluga_mcu_display SOC apollo3
  SOURCES src/display/rm69090_id.c src/display/pixel_pack.c src/input/tma525_proto.c
  OPTIONS -Wno-unknown-pragmas)
# display_rm69090.c is included by the test itself.
host_test(rm69090 SOC apollo3 SOURCES src/display/rm69090_id.c src/display/pixel_pack.c
  OPTIONS -Wno-unknown-pragmas)
host_test(spi_nor SOC apollo3 BUILTINS SOURCES src/storage/spi_nor.c)
host_test(sony_ta SOC bcm23550 BUILTINS SOURCES src/storage/sony_ta.c src/lib/inflate.c)
host_test(bh1721 SOC bcm23550 BUILTINS)
host_test(battery_bcmpmu SOC bcm23550 BUILTINS)
host_test(cprpc SOC bcm23550 BUILTINS)
host_test(cpcrash SOC bcm23550 BUILTINS)
host_test(vc4 SOC bcm23550 MMIO BUILTINS)
host_test(vc4_draw SOC bcm23550 MMIO BUILTINS SOURCES src/gpu/soft.c)
host_test(vc4_compose SOC bcm23550 MMIO BUILTINS SOURCES src/gpu/soft.c)
host_test(exynos_reset SOC exynos3250 SOURCES src/soc/exynos3250/reset_reason.c)
# display_rinato.c is included by the test itself.
host_test(rinato_display SOC exynos3250 MMIO SOURCES src/display/s6e63j0x03.c)
# display.c is included by the test itself.
host_test(dsi_phy_12nm MMIO SOURCES src/display/mdss_rest.c src/display/dsi_phy_12nm.c src/display/dsi.c
  src/soc/qcom/chip.c)
host_test(mshc SOC exynos3250 MMIO SOURCES src/soc/exynos3250/mshc_clk.c)
host_test(exynos_adc SOC exynos3250 MMIO SOURCES src/soc/exynos3250/batt_therm.c)
# uart.c is included by the test itself.
host_test(exynos_uart SOC exynos3250 MMIO SOURCES src/soc/exynos3250/uart_div.c)
# uart.c is included by the test itself.
host_test(omap3_uart SOC omap3 MMIO)
host_test(omap3_detect SOC omap3 BUILTINS SOURCES src/soc/omap3/detect.c src/lib/fdt.c src/lib/fmt.c)
host_test(charger_max77836 SOC exynos3250 SOURCES src/soc/exynos3250/batt_therm.c src/soc/charge_policy.c
          src/lib/fmt.c)
host_test(i2c_gpio SOC exynos3250 SOURCES src/soc/i2c_gpio.c)
host_test(rinato SOC exynos3250 SOURCES src/soc/exynos3250/s2mps14_rtc.c src/soc/exynos3250/board_rev.c
          src/soc/exynos3250/dsim_pkt.c src/soc/exynos3250/mshc_clk.c src/soc/exynos3250/uart_div.c
          src/soc/exynos3250/spi_div.c src/soc/exynos3250/idle_block.c
          src/soc/exynos3250/batt_therm.c src/display/s6e63j0x03.c src/civil.c)
# s2mps14.c is included by the test itself.
host_test(s2mps14 SOC exynos3250 SOURCES src/soc/exynos3250/s2mps14_rtc.c src/soc/exynos3250/idle_block.c
          src/civil.c)
host_test(ssp SOC exynos3250 SOURCES src/sensors/ssp_proto.c)
host_test(hub_ssp SOC exynos3250 BUILTINS SOURCES src/sensors/ssp_proto.c src/sensors/pedometer.c src/sensors/raise.c src/off_wrist.c)
host_test(max17048 SOURCES src/soc/max17048.c)
host_test(bms BUILTINS)
host_test(pmic BUILTINS)
host_test(battery_pm660 BUILTINS SOURCES src/board/beluga.c src/board/hoki.c src/soc/qcom/pm660_charge.c src/soc/charge_policy.c src/lib/fmt.c)
host_test(swd BUILTINS NO_HOST_H SOURCES src/lib/swd.c src/lib/crc32.c)
host_test(swd_box BUILTINS NO_HOST_H SOURCES src/lib/swd_box.c src/lib/swd.c)
host_test(swd_dp BUILTINS NO_HOST_H SOURCES src/lib/swd_dp.c src/lib/swd.c)
host_test(mcu_blackbox BUILTINS SOURCES src/sensors/mcu_blackbox.c src/lib/swd_box.c src/lib/swd.c)
host_test(libc)
host_test(adreno_paint)
# a5xx.c is included by the test itself.
host_test(a5xx MMIO SOURCES src/soc/qcom/chip.c src/gpu/a5xx_draw.c tests/a5xx_pictures.c)

add_custom_command(OUTPUT update-kernel.bin
  COMMAND dd if=/dev/zero of=update-kernel.bin bs=65536 count=1 status=none
  VERBATIM)
foreach(image update update-other)
  if(image STREQUAL update)
    set(trees catfish.dtb smelt.dtb minnow.dtb)
  else()
    set(trees catfish.dtb)
  endif()
  list(TRANSFORM trees PREPEND ${B}/ OUTPUT_VARIABLE tree_deps)
  add_custom_command(OUTPUT ${image}.img
    COMMAND ${PYTHON} ${CMAKE_SOURCE_DIR}/tools/appenddtb.py -o ${image}-tree.bin update-kernel.bin ${trees}
    COMMAND ${PYTHON} ${CMAKE_SOURCE_DIR}/tools/mkbootimg.py --kernel ${image}-tree.bin --dt qcdt.img
            --cmdline asteroid -o ${image}.img
    DEPENDS ${B}/update-kernel.bin ${B}/qcdt.img ${tree_deps} tools/appenddtb.py tools/mkbootimg.py
    VERBATIM)
endforeach()

add_test(NAME ble COMMAND ${PYTHON} tests/ble_test.py WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
add_test(NAME boot COMMAND ${PYTHON} tests/boot_test.py ${B}/qcdt.img WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
add_test(NAME pack_qcc1110 COMMAND ${PYTHON} tests/pack_qcc1110_test.py WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

# mke2fs from the same e2fsprogs as debugfs: Android's platform-tools have a mke2fs of their own.
find_program(DEBUGFS debugfs PATHS /sbin /usr/sbin)
if(NOT DEBUGFS)
  message(FATAL_ERROR "debugfs not found: the parser test's ext2 and ext4 images need e2fsprogs")
endif()
get_filename_component(e2fsprogs ${DEBUGFS} DIRECTORY)
set(MKE2FS ${e2fsprogs}/mke2fs)
foreach(fs ext4 ext2)
  file(GLOB_RECURSE fs_files CONFIGURE_DEPENDS tests/data/small-fs/${fs}/*)
  add_custom_command(OUTPUT small.${fs}
    COMMAND ${PYTHON} ${CMAKE_SOURCE_DIR}/tests/fsimage.py --mke2fs ${MKE2FS} ${fs}
            ${CMAKE_SOURCE_DIR}/tests/data/small-fs/${fs} small.${fs}
    DEPENDS tests/fsimage.py ${fs_files}
    VERBATIM)
endforeach()
foreach(args bootargs bootargs_ray bootargs-beluga panel-beluga memory memory-32)
  add_custom_command(OUTPUT ${args}.dtb
    COMMAND ${DTC} -q -a 8 -I dts -O dtb -o ${args}.dtb ${CMAKE_SOURCE_DIR}/tests/data/${args}.dts
    DEPENDS tests/data/${args}.dts
    VERBATIM)
endforeach()
add_custom_target(test-data ALL
  DEPENDS ${B}/small.ext4 ${B}/small.ext2 ${B}/qcdt.img ${BOARD_TREES} ${B}/update.img ${B}/update-other.img)
add_dependencies(parser_test test-data)
add_dependencies(update_test test-data)
add_dependencies(board_test test-data)

# Timing of the CPU's texture drawing: the soft test run with SOFT_BENCH=1 on an optimised build
# without the sanitizers. SOFT_BENCH_SRC names another soft.c to time against.
set(SOFT_BENCH_SRC src/gpu/soft.c CACHE FILEPATH "The soft.c that bench-soft times")
add_executable(soft_bench EXCLUDE_FROM_ALL tests/soft_test.c ${SOFT_BENCH_SRC} tests/host_stubs.c)
target_include_directories(soft_bench PRIVATE src src/soc/qcom tests)
set_target_properties(soft_bench PROPERTIES COMPILE_OPTIONS "" LINK_OPTIONS "")
target_compile_options(soft_bench PRIVATE -O2 ${HOST_FLAGS} -fno-builtin -include ${CMAKE_SOURCE_DIR}/tests/host.h)
add_custom_target(bench-soft COMMAND ${CMAKE_COMMAND} -E env SOFT_BENCH=1 $<TARGET_FILE:soft_bench> USES_TERMINAL)

# sx932x.c and charger_smb231.c still need the power code.
add_test(NAME power_includes
  COMMAND sh -c "! grep -l '#include \"power.h\"' src/sensors/*.c src/input/*.c src/soc/*.c src/soc/qcom/*.c \
    src/soc/bcm23550/*.c src/soc/omap3/*.c src/soc/apollo3/*.c src/soc/exynos3250/*.c \
    src/display/*.c \
    | grep -v -e src/sensors/sx932x.c -e src/soc/charger_smb231.c"
  WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

option(ENABLE_FUZZ "libFuzzer targets for the parsers of untrusted input")
if(ENABLE_FUZZ)
  include(cmake/fuzz.cmake)
endif()
