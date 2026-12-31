# The tools carry their Python version and packages for uv (PEP 723).
uv := `command -v uv || true`
python := if uv != "" { "uv run --script" } else { "python3" }
ruff := if uv != "" { "uvx ruff@0.17.6" } else { "ruff" }
clang_format := if uv != "" { "uvx clang-format@23.1.5" } else { "clang-format" }
clang_tidy_diff := if uv != "" { "uvx --from clang-tidy==23.1.8 clang-tidy-diff.py" } else { "clang-tidy-diff.py" }
# Homebrew's rustup is keg-only, and slint-viewer is a cargo install.
export PATH := env("PATH") + ":/opt/homebrew/opt/rustup/bin:" + home_directory() + "/.cargo/bin"
export CCACHE_BASEDIR := env("CCACHE_BASEDIR", justfile_directory())
export SCCACHE_BASEDIRS := env("SCCACHE_BASEDIRS", justfile_directory())
export RUSTC_WRAPPER := env("RUSTC_WRAPPER", `command -v sccache || true`)

tidy_presets := "host sim qcom omap3 bcm23550 exynos3250 apollo3 qcc1110"
fuzz_cc := if path_exists("/opt/homebrew/opt/llvm/bin/clang") == "true" { "/opt/homebrew/opt/llvm/bin/clang" } else { "clang" }
fuzz_targets := "notify weather fdt inflate delta adb ext4 squashfs fat sony_ta"
# Per call, as `just TEST=hang run`: hang stalls the main loop, abort takes a data abort, overflow
# overflows the stack.
TEST := ""
# A UI built in half the time (thin LTO), larger and slower: not for measuring speed or power.
UI_FAST := "OFF"
# Count what wakes the watch while it is asleep.
ASLEEP_STATS := "OFF"
settings := "-DTEST=" + TEST + " -DUI_FAST=" + UI_FAST + " -DASLEEP_STATS=" + ASLEEP_STATS
check_lock := env("XDG_CACHE_HOME", home_directory() / ".cache") / "asteroid-embedded/check.lock"
try_lock := if os() == "macos" { "lockf -k -s -t 0" } else { "flock -o -n" }
wait_lock := if os() == "macos" { "lockf -k" } else { "flock -o" }
# The adb serial of the watch.
SERIAL := ""
adb := if SERIAL == "" { "adb" } else { "adb -s " + SERIAL }

# The images for the application-processor watches, side by side
[parallel]
default: (build "qcom") (build "omap3") (build "bcm23550") (build "exynos3250")

# One SoC's image (qcom, omap3, bcm23550, exynos3250, apollo3 or qcc1110, which qcom has in it); other -D flags, such as -DUI_LEAVE_OUT=, stay set
build soc *flags:
    cmake --preset {{soc}} {{settings}} {{flags}}
    cmake --build --preset {{soc}}

# A quick check while working on a change: source lint, host tests and one SoC's image in build/quick, larger and slower than the real one
[parallel]
quick soc="qcom": lint-src test (_quick-build soc)

_quick-build soc:
    cmake --preset {{soc}} -B build/quick/{{soc}} {{settings}} -DUI_FAST=ON -DC_LTO=OFF
    cmake --build build/quick/{{soc}}

# Host unit tests of the console, adb, the parsers and the drivers
test:
    cmake --workflow test

# Host tests of the UI: the Cortex-A build's fonts and the Cortex-M build's text
test-ui:
    cd ui && cargo test --lib --target "$(rustc --print host-tuple)" --target-dir ../build/ui-test
    cd ui && cargo test --lib --target "$(rustc --print host-tuple)" --target-dir ../build/ui-test \
        --no-default-features --features mcu

# libFuzzer on the parsers of untrusted input (Homebrew's llvm; Apple's clang only replays the seeds): one target or all, seconds each
fuzz target="all" seconds="30":
    cmake --preset fuzz -DCMAKE_C_COMPILER={{fuzz_cc}}
    cmake --build --preset fuzz
    for t in {{ if target == "all" { fuzz_targets } else { target } }}; do \
        case $t in ext4|squashfs|fat) len=1048576;; *) len=65536;; esac; \
        mkdir -p build/fuzz/corpus/$t; \
        build/fuzz/fuzz_$t -max_total_time={{seconds}} -max_len=$len -artifact_prefix=build/fuzz/ \
            build/fuzz/corpus/$t build/fuzz/seeds/$t || exit 1; \
    done

# Boot a SoC's image over fastboot, wait for the reboot, show the log
run soc="qcom" *flags: (build soc)
    {{python}} tools/run.py --soc {{soc}} {{flags}}

# Push an image to the running firmware and check whether it can be flashed
update-check soc="qcom": (build soc)
    {{adb}} push build/{{soc}}/asteroid.img /boot.img
    {{adb}} shell update check

# The SRAM test image for `mcu ramrun`
ramtest:
    cmake --preset apollo3 {{settings}}
    cmake --build --preset apollo3 --target ramtest-bin

# The Cortex-M UI under Unicorn: heap peak and PNG per screen in build/apollo3/ui-emu; -D flags such as -DUI_EMU_HEAP=, -DUI_EMU_SIZE= or -DUI_EMU_PROFILE= stay set
ui-emu *flags:
    cmake --preset apollo3 {{settings}} {{flags}}
    cmake --build --preset apollo3 --target ui-emu

# Disassemble a SoC's firmware into build/<soc>/asteroid.dis
disasm soc="qcom": (build soc)
    arm-none-eabi-objdump -d build/{{soc}}/asteroid.elf > build/{{soc}}/asteroid.dis

# The UI on Theme's default screen with live reload; icons are drawn by the firmware, so it shows none
preview:
    cmake --preset qcom {{settings}}
    cmake --build --preset qcom --target cargo-build_asteroid_ui
    slint-viewer -I "$(dirname "$(ls -t build/ui-build/cortex-a7-*/armv7a-none-eabihf/*/build/asteroid-ui-*/out/codes.slint | head -1)")" \
        --auto-reload --load-data tools/preview/watchface.json ui/ui/preview.slint

# The firmware in a window: --size WxH, --round, --scale N, --headless, --adb PORT (see --help)
sim *args: _sim-build
    build/sim/asteroid-sim {{args}}

# Compare the simulator's screens with tests/sim/screens.txt; --update writes the new hashes
sim-check *flags: _sim-build
    {{python}} tests/sim/check.py {{flags}}

_sim-build:
    cmake --preset sim {{settings}}
    cmake --build --preset sim

# Time Agenda-like text repaints on the host, with the UI's Slint
textbench:
    cd ui/textbench && cargo run --release --target "$(rustc --print host-tuple)" --target-dir ../../build/textbench

# Time the CPU's texture drawing; -DSOFT_BENCH_SRC=<file> on the host preset names another soft.c
bench-soft *flags:
    cmake --preset host {{flags}}
    cmake --build --preset host --target bench-soft

# Flash the coprocessor from the firmware on the application processor (beluga)
beluga-mcu-flash image="build/apollo3/asteroid.bin":
    {{adb}} push {{image}} /mcu.bin
    {{adb}} shell mcu flash

# Everything to run before a merge, one worktree at a time
check:
    @mkdir -p "$(dirname "{{check_lock}}")"
    @{{try_lock}} "{{check_lock}}" true || echo "Waiting for the just check of another worktree to finish"
    @{{wait_lock}} "{{check_lock}}" "{{just_executable()}}" TEST={{quote(TEST)}} UI_FAST={{UI_FAST}} ASLEEP_STATS={{ASLEEP_STATS}} _check

_check: lint test test-ui default (build "apollo3") ramtest sim-check

# Check Python, format strings, C formatting and the Rust UI
lint: lint-src lint-tidy (lint-ui "qcom") (lint-ui "omap3") (lint-ui "bcm23550") (lint-ui "exynos3250") (lint-ui "apollo3") lint-textbench

lint-src:
    {{ruff}} check tools tests
    {{ruff}} format --check tools tests
    {{python}} tools/fmtcheck.py
    find src tests tools -name '*.[ch]' -print0 | xargs -0 {{clang_format}} --dry-run -Werror

lint-tidy base="main":
    for preset in {{tidy_presets}}; do cmake --preset $preset {{settings}} --log-level=WARNING || exit 1; done
    mkdir -p build/tidy
    jq -s add {{prepend("build/", append("/compile_commands.json", tidy_presets))}} > build/tidy/compile_commands.json
    cmake -DOUT=build/tidy/gitrev.h -P cmake/gitrev.cmake
    git diff -U0 --merge-base {{base}} -- src tests > build/tidy/changes.diff
    status=0; for args in '-regex .*\.c$' '-regex .*\.h$ -extra-arg=-include -extra-arg=asteroid.h'; do \
        SDKROOT="$(xcrun --show-sdk-path 2>/dev/null)" {{clang_tidy_diff}} -p1 -path build/tidy -quiet -hide-progress $args \
            -extra-arg=-idirafter{{justfile_directory()}}/build/tidy \
            -extra-arg=-idirafter"$(arm-none-eabi-gcc -print-sysroot)/include" < build/tidy/changes.diff || status=1; \
    done; exit $status

lint-ui soc:
    cd ui && cargo fmt --check
    cmake --preset {{soc}} {{settings}}
    cmake --build --preset {{soc}} --target clippy

lint-textbench:
    cd ui/textbench && cargo fmt --check
    cd ui/textbench && cargo clippy --no-deps --release --target "$(rustc --print host-tuple)" \
        --target-dir ../../build/textbench -- -D warnings

# Format C, Python and Rust in place
format:
    find src tests tools -name '*.[ch]' -print0 | xargs -0 {{clang_format}} -i
    {{ruff}} format tools tests
    cd ui && cargo fmt
    cd ui/textbench && cargo fmt

clean:
    rm -rf build
