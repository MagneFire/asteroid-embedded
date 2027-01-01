# What every watch runs: the services, the UI's glue and the Bluetooth host, with no assumption
# about the processor or the storage.
set(SRCS
  src/main.c src/version.c src/prof.c src/settings.c src/alarm.c src/clockapps.c src/calc.c src/game.c
  src/agenda.c src/fitness.c src/workout.c src/hrlog.c
  src/power.c src/power_policy.c src/brightness_policy.c src/brightness.c src/off_wrist.c src/sched.c src/stats.c src/app.c src/actions.c src/events.c src/present.c
  src/handpose.c src/input/crown_steps.c src/input/stroke.c
  src/civil.c src/log.c src/reboot_target.c src/lib/ramoops.c src/board/drivers.c src/sensors/wants.c src/sensors/service.c
  src/sensors/steps.c src/sensors/floors.c src/sensors/auto_brightness.c src/sensors/orient.c src/input/haptics.c
  src/soc/charge_policy.c src/audio/speaker.c
  src/lib/libc.c src/lib/delay.c src/lib/reg.c src/lib/fmt.c src/lib/fdt.c src/lib/crc32.c src/ui/ui.c src/ui/stack.c src/ui/rotation.c
  src/ui/note_list.c
  src/bt/npl.c src/bt/transport.c src/bt/store.c src/bt/gatt.c src/bt/gatt_console.c src/bt/host.c src/bt/adv.c
  src/console/console.c src/console/cmd_system.c src/console/cmd_display.c src/console/cmd_power.c
  src/console/cmd_hw.c src/console/cmd_bt.c src/console/cmd_app.c src/storage/storage_cmd.c
  src/sensors/hub_cmd.c
  src/notify/notify.c src/media/media.c src/weather/weather.c src/storage/kv.c src/storage/crashlog.c
  src/lib/utf8.c)

# The application processors: MMU, eMMC, USB, a frame buffer, and HCI over a UART.
set(SRCS_ap
  src/start.S src/soc/cache.S src/soc/stacks.c src/frame.c src/soc/mmu.c src/soc/exceptions.c
  src/soc/max17050.c src/soc/gauge_max17050.c
  src/sensors/hub_m4.c src/sensors/m4_proto.c src/input/mxt.c src/input/touch_mxt.c
  src/input/haptics_ldo.c
  src/display/backlight_lm3535.c src/display/fbcon.c src/display/flatmesh.c
  src/bt/hci.c src/bt/gatt_file.c src/lib/inflate.c src/lib/delta.c src/usb/usb.c src/usb/adb.c src/usb/ramfs.c src/screenshot/screenshot.c
  src/screenshot/jpeg.c
  src/storage/emmc.c src/storage/ext4.c src/storage/rootfs.c src/storage/firmware.c src/storage/squashfs.c
  src/storage/fat.c src/lib/lz4.c src/storage/store.c src/storage/bootimg.c src/storage/update.c
  third_party/tinyusb/src/tusb.c third_party/tinyusb/src/common/tusb_fifo.c third_party/tinyusb/src/device/usbd.c
  third_party/tinyusb/src/class/cdc/cdc_device.c)

# The APQ8026, APQ8009W and SDA429W watches, all in one image. board_test checks each of them against its tree.
set(QCOM_BOARDS sturgeon sparrow smelt catfish dory lenok swift narwhal sawfish ray firefish beluga hoki)
set(QCOM_BOARD_SRCS ${QCOM_BOARDS})
list(TRANSFORM QCOM_BOARD_SRCS PREPEND src/board/)
list(TRANSFORM QCOM_BOARD_SRCS APPEND .c)

set(SRCS_qcom ${SRCS_ap}
  src/soc/qcom/init.c src/soc/qcom/chip.c src/soc/qcom/mmu.c src/soc/gic.c src/soc/qcom/timer.c
  src/soc/qcom/wdt.c src/soc/qcom/spmi.c src/soc/qcom/pmic.c src/soc/qcom/bms.c src/soc/qcom/reboot.c
  src/soc/qcom/ram_boot.c src/soc/jump.S
  src/soc/qcom/scm.c src/soc/qcom/smccc.c src/soc/qcom/qseecom.c src/soc/qcom/bg_pil.c src/soc/qcom/bg_image.S
  src/soc/qcom/bgcom.c src/soc/qcom/tlmm.c src/soc/qcom/clock.c src/soc/qcom/spm.c src/soc/qcom/psci.c src/soc/qcom/suspend.S
  src/soc/qcom/i2c_qup.c src/soc/qcom/spi_qup.c src/soc/qcom/uart_dm.c src/soc/qcom/rpm.c
  src/soc/qcom/smem_find.c src/soc/qcom/mdt.c src/soc/qcom/smd.c src/soc/qcom/wcnss.c src/soc/qcom/wcnss_msg.c
  src/soc/qcom/swd_phy.c src/sensors/mcu_swd.c src/sensors/mcu_blackbox.c src/lib/swd.c src/lib/swd_box.c src/lib/swd_dp.c
  src/board/detect.c src/board/touch_size.c ${QCOM_BOARD_SRCS} src/soc/qcom/console.c
  src/sensors/hub_stm32.c src/sensors/hub_em7184.c src/sensors/hub_lis3dsh.c src/sensors/hub_lsm6ds3.c
  src/sensors/hub_icm40604.c src/sensors/hub_mpu6515.c src/sensors/pedometer.c src/sensors/pah8001.c
  src/sensors/pah8011.c
  src/sensors/hr.c src/sensors/raise.c src/sensors/ak09918.c src/sensors/bmp280.c src/sensors/compass.c src/sensors/fusion.c
  src/compass_app.c src/sensors/hub_nanohub.c src/sensors/hr_accept.c src/sensors/nanohub_proto.c
  src/sensors/hub_xpro.c src/sensors/xpro_proto.c
  src/sensors/hub_snshub.c src/sensors/hub_bg.c src/sensors/bg_proto.c src/companion/wire.c src/companion/proto.c
  src/sensors/light_tsl2584.c src/sensors/tsl2584.c src/sensors/light_al3320.c src/sensors/light_ltr308.c src/sensors/ltr308.c
  src/input/touch_rmi4.c src/input/touch_it7260.c src/input/fts.c src/input/touch_fts.c src/input/hx852x.c
  src/input/touch_hx852x.c src/input/touch_tma525.c src/input/tma525_proto.c
  src/input/raydium.c src/input/touch_raydium.c
  src/input/haptics_drv2605.c src/input/haptics_pmic.c src/input/haptics_pm660.c src/input/haptics_gp.c src/input/haptics_aw8624.c
  src/display/backlight_lm3530.c src/display/backlight_lm36272.c src/display/hands_sop716.c
  src/input/crown_paj9124.c src/input/crown_pat9126.c src/soc/qcom/battery_pmic_gauge.c
  src/soc/qcom/battery_pm660.c src/soc/qcom/pm660_charge.c
  src/display/display.c src/display/mdp3.c src/display/mdss_rest.c src/display/dsi_phy_12nm.c src/display/dsi.c src/soc/charger_smb231.c src/soc/charger_fan54511.c
  src/soc/charger_mp2661.c src/soc/mp2661.c
  src/soc/stc3117.c src/soc/gauge_stc3117.c src/soc/bq27421.c src/soc/gauge_bq27421.c src/gpu/a3xx.c
  src/gpu/a5xx.c src/gpu/a5xx_draw.c src/gpu/draw.c src/gpu/paint.c src/gpu/soft.c src/gpu/qcom_compose.c
  src/bt/bcm.c src/bt/qca.c src/usb/dcd_ci_hs_msm.c src/usb/port_ci_hs_msm.c src/storage/emmc_msm.c)

set(SRCS_omap3 ${SRCS_ap}
  src/soc/omap3/init.c src/soc/omap3/intc.c src/soc/omap3/timer.c src/soc/omap3/wdt.c src/soc/omap3/clock.c
  src/soc/omap3/gpio.c src/soc/omap3/i2c.c src/soc/omap3/tps65912.c src/soc/omap3/reboot.c src/soc/jump.S src/soc/omap3/sleep.c
  src/soc/omap3/detect.c src/soc/omap3/rtc.c src/soc/omap3/hsmmc.c src/soc/omap3/dss.c src/soc/omap3/uart.c
  src/board/minnow.c src/gpu/soft.c src/gpu/sgx.c src/gpu/sgx_image.c src/gpu/sgx_draw.c src/gpu/sgx_scene_data.c
  src/gpu/sgx_compose.c src/gpu/sgx_paint.c src/gpu/sgx_cmd.c src/soc/omap3/console.c src/display/display_minnow.c src/usb/dcd_musb_omap3.c
  src/usb/port_musb_omap3.c src/bt/ti.c)

set(SRCS_bcm23550 ${SRCS_ap}
  src/soc/gic.c
  src/soc/bcm23550/init.c src/soc/bcm23550/detect.c src/soc/bcm23550/clock.c src/soc/bcm23550/pinmux.c
  src/soc/bcm23550/gpio.c src/soc/bcm23550/timer.c src/soc/bcm23550/wdt.c src/soc/bcm23550/reboot.c
  src/soc/bcm23550/sleep.c src/soc/bcm23550/modem.c src/soc/bcm23550/ipc.c src/soc/bcm23550/cprpc.c src/soc/bcm23550/cpcrash.c src/soc/bcm23550/dormant.S src/soc/bcm23550/i2c_bsc.c src/soc/bcm23550/uart_dw.c
  src/soc/bcm23550/pmu.c src/soc/bcm23550/battery_bcmpmu.c src/soc/bcm23550/console.c
  src/board/tetra.c src/gpu/soft.c src/gpu/vc4.c src/gpu/vc4_draw.c src/gpu/vc4_compose.c
  src/display/display_tetra.c src/display/backlight_lm3630a.c
  src/input/touch_rmi4.c src/input/haptics_audioh.c
  src/sensors/hub_em7180.c src/sensors/light_bh1721.c src/compass_app.c
  src/storage/emmc_bcm.c src/storage/sony_ta.c
  src/bt/bcm.c src/usb/dcd_dwc2_kona.c src/usb/port_dwc2_bcm.c)

# rinato's Exynos 3250.
set(SRCS_exynos3250 ${SRCS_ap}
  src/soc/gic.c
  src/soc/exynos3250/init.c src/soc/exynos3250/detect.c src/soc/exynos3250/timer.c
  src/soc/exynos3250/wdt.c src/soc/exynos3250/reboot.c src/soc/jump.S src/soc/exynos3250/reset_reason.c
  src/soc/exynos3250/console.c src/soc/exynos3250/gpio.c src/soc/exynos3250/i2c.c
  src/soc/exynos3250/clock.c src/soc/exynos3250/cpu_opp.c src/soc/exynos3250/unused.c
  src/soc/exynos3250/cmu.c src/soc/exynos3250/mshc.c src/soc/exynos3250/mshc_clk.c
  src/soc/exynos3250/uart.c src/soc/exynos3250/uart_div.c
  src/soc/exynos3250/adc.c src/soc/exynos3250/batt_therm.c
  src/soc/exynos3250/spi.c src/soc/exynos3250/spi_div.c
  src/soc/exynos3250/s2mps14.c src/soc/exynos3250/s2mps14_rtc.c src/soc/exynos3250/board_rev.c
  src/soc/i2c_gpio.c src/soc/max77836.c src/soc/charger_max77836.c src/soc/max17048.c
  src/soc/gauge_max17048.c src/soc/exynos3250/sleep.c src/soc/exynos3250/idle_block.c src/soc/exynos3250/resume.S
  src/soc/exynos3250/dsim.c src/soc/exynos3250/dsim_pkt.c
  src/display/display_rinato.c src/display/s6e63j0x03.c src/board/rinato.c src/gpu/soft.c
  src/input/mms128s.c src/input/mms128s_config.c src/input/touch_mms128s.c
  src/sensors/hub_ssp.c src/sensors/ssp_proto.c src/sensors/pedometer.c src/sensors/raise.c
  src/gpu/soft_compose.c src/usb/dcd_dwc2_exynos.c src/usb/port_dwc2_exynos.c src/bt/bcm.c)

# The OPPO Watch's Apollo3 Blue microcontroller: no USB, eMMC or frame buffer; the store is in its
# flash and the console goes over SWD.
set(SRCS_apollo3
  src/soc/apollo3/start.S src/soc/stacks.c src/soc/apollo3/nvic.c src/soc/apollo3/fault.c src/soc/apollo3/init.c
  src/soc/apollo3/timer.c src/soc/apollo3/wdt.c src/soc/apollo3/gpio.c src/soc/apollo3/iom.c
  src/soc/apollo3/sleep.c src/soc/apollo3/reboot.c src/soc/apollo3/flash.c src/soc/apollo3/faultkeep.c src/soc/apollo3/adc.c
  src/soc/apollo3/detect.c src/board/touch_size.c src/soc/apollo3/swdbox.c src/soc/apollo3/swdwake.c src/soc/apollo3/burst.c
  src/soc/apollo3/power_mcu.c src/soc/apollo3/absent.c src/soc/apollo3/ios.c src/soc/apollo3/console.c
  src/soc/apollo3/nor.c
  src/frame_mcu.c src/display/flatmesh_mcu.c src/board/beluga_mcu.c src/display/display_rm69090.c
  src/display/rm69090_id.c src/display/pixel_pack.c src/input/touch_tma525.c src/input/tma525_proto.c
  src/input/haptics_aw8624.c src/sensors/hub_lsm6dso.c src/sensors/afe4900.c src/sensors/hr.c src/sensors/raise.c
  src/sensors/compass.c src/sensors/fusion.c src/sensors/ak09918.c src/sensors/lps22hh.c
  src/sensors/light_tsl258x.c src/sensors/tsl258x.c src/sensors/sx932x.c src/storage/store_flash.c src/storage/none.c
  src/storage/spi_nor.c
  src/bt/bleif.c src/bt/bleif_hci.c src/bt/bleif_proto.c src/bt/apollo3_ble_patch.c
  src/companion/wire.c src/companion/link.c src/companion/proto.c src/companion/companion.c
  src/companion/sensors.c
  src/compass_app.c)

# hoki's QCC1110: only its sensors and the crown, with the AP's drivers for them.
set(SRCS_qcc1110
  src/soc/qcc1110/start.S src/soc/qcc1110/image_info.c src/soc/qcc1110/main.c src/soc/qcc1110/clk.c src/soc/qcc1110/irq.c
  src/soc/qcc1110/power.c
  src/soc/qcc1110/timer.c src/soc/qcc1110/gpio.c src/soc/qcc1110/i2c.c src/soc/qcc1110/spi.c
  src/soc/qcc1110/spis.c src/soc/qcc1110/log.c src/soc/qcc1110/absent.c src/soc/qcc1110/motion.c
  src/soc/qcc1110/bmi26x.c src/sensors/bg_proto.c src/sensors/ak09918.c src/sensors/pedometer.c
  src/sensors/raise.c src/sensors/light_ltr308.c src/sensors/ltr308.c src/input/crown_pat9126.c
  src/lib/libc.c src/lib/fmt.c src/lib/reg.c)
