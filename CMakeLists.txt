cmake_minimum_required(VERSION 4.3)
project(asteroid LANGUAGES C)

set(SOC qcom CACHE STRING "The SoC to build for: qcom (APQ8026), omap3 (OMAP3630), bcm23550, exynos3250, apollo3 (Apollo3 Blue), qcc1110 (hoki's MCU), host for the tests, or sim for the simulator")
set_property(CACHE SOC PROPERTY STRINGS qcom omap3 bcm23550 exynos3250 apollo3 qcc1110 host sim)
option(UI_FAST "A UI built in half the time (thin LTO), larger and slower: not for measuring speed or power")
set(TEST "" CACHE STRING "A fault test build: hang (stalls the main loop), abort (takes a data abort) or overflow (overflows the stack)")
option(C_LTO "Link-time optimisation of the C code; off, the image is larger but links sooner" ON)
option(ASLEEP_STATS "Count what wakes the watch while it is asleep")

# The tools carry their Python version and packages for uv (PEP 723).
find_program(UV uv)
if(UV)
  set(PYTHON ${UV} run --script)
else()
  find_program(PYTHON3 python3 REQUIRED)
  set(PYTHON ${PYTHON3})
endif()

find_program(CCACHE ccache)
if(CCACHE AND NOT DEFINED CMAKE_C_COMPILER_LAUNCHER)
  set(CMAKE_C_COMPILER_LAUNCHER ${CCACHE})
endif()
file(RELATIVE_PATH source_prefix ${CMAKE_BINARY_DIR} ${CMAKE_SOURCE_DIR})
set(PREFIX_MAP -ffile-prefix-map=${CMAKE_SOURCE_DIR}/= -ffile-prefix-map=${source_prefix}=)

include(cmake/sources.cmake)

# For the tests and the simulator. The firmware prints its 32-bit longs with %lu, which its own
# printf reads as 32 bits.
set(HOST_FLAGS -fno-omit-frame-pointer -Wall -Wextra -Wno-unused-parameter -Wno-format -U_FORTIFY_SOURCE)

if(NOT SOC MATCHES "^(sim|qcc1110)$")
  find_program(DTC dtc REQUIRED)
  include(cmake/trees.cmake)
endif()
if(SOC STREQUAL host)
  include(cmake/tests.cmake)
elseif(SOC STREQUAL sim)
  include(cmake/sim.cmake)
elseif(SOC STREQUAL qcc1110)
  include(cmake/qcc1110.cmake)
else()
  include(cmake/firmware.cmake)
endif()
