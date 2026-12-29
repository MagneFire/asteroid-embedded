set(B ${CMAKE_BINARY_DIR})

foreach(board ${QCOM_BOARDS} minnow tetra)
  add_custom_command(OUTPUT ${board}.dtb
    COMMAND ${DTC} -Wno-unit_address_vs_reg -a 8 -I dts -O dtb -o ${board}.dtb ${CMAKE_SOURCE_DIR}/dts/${board}.dts
    DEPENDS dts/${board}.dts
    VERBATIM)
endforeach()

# One tree per watch: each bootloader picks the one whose board-id it has. A new tree goes last, so
# the entries before it stay as they are. The bootloader of dory and lenok reads entries of its own
# layout, after the others.
set(QCDT_TREES sparrow.dtb sturgeon.dtb smelt.dtb catfish.dtb swift.dtb narwhal.dtb sawfish.dtb
  beluga.dtb hoki.dtb)
list(TRANSFORM QCDT_TREES PREPEND ${B}/ OUTPUT_VARIABLE qcdt_deps)
add_custom_command(OUTPUT qcdt.img
  COMMAND ${PYTHON} ${CMAKE_SOURCE_DIR}/tools/qcdt.py -o qcdt.img ${QCDT_TREES} --lge dory.dtb --lge lenok.dtb
  DEPENDS ${qcdt_deps} ${B}/dory.dtb ${B}/lenok.dtb tools/qcdt.py
  VERBATIM)
