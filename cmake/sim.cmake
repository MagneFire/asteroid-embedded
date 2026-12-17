# Without SDL, only --headless: for CI.
find_package(SDL3 CONFIG)

option(SIM_SANITIZE "The simulator with AddressSanitizer and UBSan")
if(SIM_SANITIZE)
  set(SANITIZE -fsanitize=address,undefined -fno-sanitize=nonnull-attribute)
endif()
# The firmware prints its 32-bit longs with %lu, which its own printf reads as 32 bits.
add_compile_options(-g -O1 -fno-omit-frame-pointer -Wall -Wextra -Wno-unused-parameter -Wno-format
                    -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=0 -fno-common ${SANITIZE})
add_link_options(${SANITIZE})
include_directories(src src/soc/sim ${CMAKE_BINARY_DIR} src/usb src/bt/port)
add_compile_definitions(HAVE_COMPASS)
include(cmake/common.cmake)

# The host's C library takes the place of the firmware's.
set(SIM_SHARED ${SRCS})
list(REMOVE_ITEM SIM_SHARED src/lib/libc.c)
set(SRCS_sim ${SIM_SHARED}
  src/frame_mcu.c src/display/flatmesh_mcu.c src/compass_app.c src/usb/adb.c src/usb/ramfs.c src/screenshot/jpeg.c
  src/storage/none.c
  src/soc/sim/sim.c src/soc/sim/board.c src/soc/sim/display.c src/soc/sim/store.c src/soc/sim/absent.c src/soc/sim/console.c
  src/soc/sim/adb_tcp.c src/input/stroke.c)
if(SDL3_FOUND)
  list(APPEND SRCS_sim src/soc/sim/window.c)
else()
  list(APPEND SRCS_sim src/soc/sim/window_none.c)
endif()
set_source_files_properties(src/main.c PROPERTIES COMPILE_DEFINITIONS main=firmware_main)

set(config "")
file(CONFIGURE OUTPUT config.h CONTENT "${config}")
corrosion_import_crate(MANIFEST_PATH ui/Cargo.toml CRATE_TYPES staticlib NO_STD LOCKED PROFILE mcu
                       NO_DEFAULT_FEATURES FEATURES mcu)
set(UI_LEAVE_OUT "" CACHE STRING "UI parts the simulator leaves out (comma separated)")
corrosion_set_env_vars(asteroid_ui UI_LEAVE_OUT=${UI_LEAVE_OUT})

add_executable(asteroid-sim ${SRCS_sim} ${NIMBLE_SRCS} ${MBEDTLS_SRCS})
add_dependencies(asteroid-sim gitrev)
find_package(ZLIB REQUIRED)
target_link_libraries(asteroid-sim PRIVATE asteroid_ui-static ZLIB::ZLIB m)
if(SDL3_FOUND)
  target_link_libraries(asteroid-sim PRIVATE SDL3::SDL3)
endif()
