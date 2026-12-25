# asteroid-embedded

Bare-metal smartwatch firmware with the AsteroidOS user interface.
One small image per SoC family covers multiple watches, aiming for fast
startup and low power use.
Syncs over Bluetooth LE with AsteroidOSSync and Gadgetbridge.

## Supported watches

> **Recommended watch: OPPO Watch (`beluga` / `beluga-mcu`).**
> Open-source firmware runs on both the application processor and the
> coprocessor, including Bluetooth and the display on the MCU.

| Watch | Codename | SoC | Preset |
|---|---|---|---|
| Huawei Watch | `sturgeon` | APQ8026 | `qcom` |
| ASUS ZenWatch 2 | `sparrow` | APQ8026 | `qcom` |
| Moto 360 2015 | `smelt` | APQ8026 | `qcom` |
| LG G Watch | `dory` | APQ8026 | `qcom` |
| LG G Watch R | `lenok` | APQ8026 | `qcom` |
| LG Watch W7 | `narwhal` | APQ8009 | `qcom` |
| TicWatch Pro | `catfish` | APQ8009W | `qcom` |
| ASUS ZenWatch 3 | `swift` | APQ8009W | `qcom` |
| Huawei Watch 2 | `sawfish` | APQ8009W | `qcom` |
| Skagen Falster 2 | `ray` | APQ8009W | `qcom` |
| Fossil Gen 4 | `firefish` | APQ8009W | `qcom` |
| OPPO Watch 41 mm & 46 mm | `beluga` | APQ8009W | `qcom` |
| OPPO Watch 41 mm & 46 mm | `beluga-mcu` | Ambiq Apollo3 Blue | `apollo3` |
| Moto 360 2014 | `minnow` | TI OMAP3630 | `omap3` |
| Sony SmartWatch 3 | `tetra` | Broadcom BCM23550 | `bcm23550` |
| Samsung Gear 2 | `rinato` | Samsung Exynos 3250 | `exynos3250` |

## Build

Clone with submodules (`git submodule update --init --recursive`) to fetch
`third_party/`.

Prerequisites: CMake 4.3 or later, Ninja, `just`, `arm-none-eabi-gcc`, `dtc`,
Python 3 (or `uv`, used automatically when available), and Rust (with
`rustup target add armv7a-none-eabihf`, and `rustup target add
thumbv7em-none-eabihf` and `rustup component add rust-src` for `apollo3`).

Each SoC has a CMake preset and separate build directory.
The image is available at `build/<preset>/asteroid.img`, or
`build/apollo3/asteroid.bin` for `apollo3`.
Run `just --list` to see all available recipes.

```sh
just                           # build qcom, omap3, bcm23550, and exynos3250 in parallel
just build omap3               # build a single SoC (qcom, omap3, bcm23550, exynos3250, or apollo3)
just UI_FAST=ON build qcom     # faster UI build (thin LTO, larger binary)
just TEST=hang build qcom      # hang the main loop (watchdog test)
just TEST=abort build qcom     # trigger a data abort (fault-record test)
```

## Architecture

A single image is used for all devices sharing a SoC family.
The `qcom` image includes a device tree for each model (in a QCDT table and
appended to the kernel).
The bootloader passes the matching device tree and the firmware detects the
board from the `compatible` property.
Where watches share a device tree, the bootloader's command line or the
panel size decides.
SoC-specific code is located in `src/soc/<soc>`, and per-device configuration
(pins, buses, panel timing, battery curve, Bluetooth patch, and drivers) is
defined in `src/board/<watch>.c`.

The UI in `ui/` is a `no_std` Slint crate built as a static library using
Corrosion and linked into the firmware.
Layout sizes are relative to the screen dimensions so the same build works on
different display sizes.
`qcom` uses the Adreno A3xx driver, `omap3` (`minnow`) uses the PowerVR SGX
driver, and `bcm23550` (`tetra`), `exynos3250` (`rinato`), and `apollo3`
(`beluga-mcu`) use CPU rendering.

No vendor firmware is included in the images.
On application-processor targets, GPU microcode, Bluetooth patches or
WCNSS firmware (and NV data), and sensor-hub firmware are loaded at boot
from the device partitions (ext4, squashfs, or FAT, using the paths in
each board table).

## Run

### Application-processor targets (`qcom`, `omap3`, `bcm23550`, `exynos3250`)

Boot into fastboot (on `rinato`, via U-Boot in the boot partition), or let
`tools/run.py` reboot a running firmware using `adb`:

```sh
just run                                                # build qcom, fastboot boot, show log
just run omap3 --adb-serial asteroid-minnow             # build and run minnow
tools/run.py --attach --adb-serial asteroid-smelt       # attach to an already running device
tools/run.py --pstore --soc omap3                       # read minnow log from Linux pstore
```

Use `--serial` and `--adb-serial` when multiple devices are connected, since
the fastboot serial and the firmware `asteroid-<board>` adb serial differ.

When running, the firmware provides an `adb` interface: `adb shell` for the
command console (`help` to list commands), `adb push`/`adb pull` for a RAM
file table, and `adb reboot bootloader` to return to fastboot.
Logs and fault records are stored in DRAM across a warm reset.
After a crash, `tools/run.py` can fetch them using `fastboot oem ramoops raw`
(supported by `lk2nd`, for example built with `LK2ND_FORCE_FASTBOOT=1` and
`SCRATCH_SIZE=0x0F000000` on `sturgeon`) and symbolize addresses with
`addr2line`.
On targets without that fastboot command (such as `minnow`), `--pstore` can be
used to read the same region from `/sys/fs/pstore` in Linux after a reset.

### OPPO Watch coprocessor (`apollo3` / `beluga-mcu`)

`beluga-mcu` has no USB or eMMC.
Flashing and console access use SWD from Linux on the application processor
via `swdtool`:

```sh
just build apollo3
just swdtool                   # cross-compile tools/beluga/swdtool for Linux on beluga
just beluga-mcu-flash          # push swdtool and flash build/apollo3/asteroid.bin
just beluga-mcu-shell          # interactive console via SWD
```

With this firmware on the application processor (`beluga`), the `mcu`
console command drives SWD directly (`adb shell mcu` lists subcommands;
MCU crash dumps go to `/mcu-crash-{0,1}.txt`):

```sh
just beluga-mcu-flash-adb      # push build/apollo3/asteroid.bin and flash it
adb shell mcu backup           # dump flash and info space into /mcu.*
adb shell mcu shell            # interactive MCU console, ctrl-] to leave
```

## Testing & development

```sh
just check      # everything to run before a merge
just test       # host unit tests (drivers, parsers, GPU, adb, console, apps)
just lint       # ruff, fmtcheck, clang-format, cargo fmt, clippy
just format     # format C, Python, and Rust in place
just preview    # live-reload UI preview in slint-viewer
just sim        # the firmware in a window on this computer
just sim-check  # compare the simulator's screens with tests/sim
just fuzz       # libFuzzer on the parsers of untrusted input (needs Homebrew's llvm on macOS)
```

The host tests build their ext2 and ext4 images with e2fsprogs.

### Simulator

`just sim` builds the firmware for this computer (`SOC=sim`) and runs it in an SDL3 window
(`brew install sdl3`). It is the watch's own main loop, services and UI, drawn line by line as on
the Cortex-M build, with `src/soc/sim` in place of the hardware:

| Watch | Simulator |
|---|---|
| touch panel | left mouse button |
| power key | right mouse button or Escape, held as long as it is held |
| crown | mouse wheel |
| charger, raise, wrist, steps, heart rate, battery, compass | the console's `sim` command |
| serial console | the terminal |
| USB adb | `adb connect 127.0.0.1:5555` (`--adb PORT`) |
| eMMC store, log across resets | `build/sim/state` (`--state DIR`) |

`sim` takes commands like `sim hr 72`, `sim steps 500` or `sim key press` (`help` lists them all).
P saves the screen into the state directory, and `shot` saves it there as `screen.png` and for
`adb pull` as `screen.jpg`. `--size 320x320 --round` gives a round watch, `--scale 2` a bigger
window, and `--headless` no window at all; without SDL3 the build is headless only. Bluetooth, the
GPU paths and the vendor files of the application processors are not simulated.

## License

GPL-3.0-or-later (see [LICENSE](LICENSE)).
Third-party code and assets keep their respective licenses:

- **TinyUSB** (`third_party/tinyusb`, ChipIdea, Mentor MUSB, and Synopsys DWC2 ports): MIT
- **Apache Mynewt NimBLE** (`third_party/nimble`): Apache-2.0
- **Mbed TLS** (`third_party/mbedtls`): Apache-2.0 OR GPL-2.0-or-later
- **Slint** (`third_party/slint`): GPL-3.0-only
- **5x12 console font** (`src/display/font5x12.h`, from AOSP): BSD
- **FlatMesh geometry** (`src/display/flatmesh_geometry.h`, from `qml-asteroid`): BSD-3-Clause
- **Fonts** (`ui/fonts/`): Noto Sans, Noto Sans SC/KR/Arabic/Hebrew/Thai/Devanagari/Symbols/Symbols 2/Math
  and Noto Emoji (OFL-1.1), Raleway (OFL-1.1), Roboto (Apache-2.0); all but Raleway cut down by
  `tools/notofont.py` from the upstream files `ui/fonts/sources.toml` names
- **Icons** (`ui/icons/`, from `asteroid-icons-ion`): MIT
