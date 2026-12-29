set(CMAKE_C_STANDARD 11)
set(CMAKE_C_EXTENSIONS ON)
include(cmake/nimble.cmake)
include_directories(SYSTEM ${NIMBLE_INCLUDES})
add_compile_definitions(MBEDTLS_CONFIG_FILE="bt_mbedtls_config.h")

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
