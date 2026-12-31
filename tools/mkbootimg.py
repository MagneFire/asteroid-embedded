#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.11"
# dependencies = []
# ///
"""Wrap a flat binary, an optional ramdisk and an optional device-tree table
into an Android boot image (header version 0) the way the Qualcomm bootloader
expects it. Without a table the bootloader looks for trees after the kernel
(see appenddtb.py)."""

import argparse, hashlib, struct

PAGE = 2048


def pad(b):
    return b + b"\0" * (-len(b) % PAGE)


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--kernel", required=True)
    p.add_argument("--ramdisk")
    p.add_argument("--dt")
    p.add_argument("--output", "-o", required=True)
    p.add_argument("--kernel-addr", type=lambda s: int(s, 0), default=0x00008000)
    p.add_argument("--ramdisk-addr", type=lambda s: int(s, 0), default=0x02000000)
    p.add_argument("--second-addr", type=lambda s: int(s, 0), default=0)
    p.add_argument("--tags-addr", type=lambda s: int(s, 0), default=0x01E00000)
    p.add_argument("--cmdline", default="")
    p.add_argument("--empty-page", action="store_true")
    p.add_argument("--max-size", type=lambda s: int(s, 0))
    a = p.parse_args()
    kernel = open(a.kernel, "rb").read()
    dt = open(a.dt, "rb").read() if a.dt else b""
    ramdisk = open(a.ramdisk, "rb").read() if a.ramdisk else b""
    sha = hashlib.sha1()
    for blob in (kernel, ramdisk, b"", dt):
        sha.update(blob)
        sha.update(struct.pack("<I", len(blob)))
    hdr = struct.pack(
        "<8sIIIIIIIII",
        b"ANDROID!",
        len(kernel),
        a.kernel_addr,
        len(ramdisk),
        a.ramdisk_addr,
        0,
        a.second_addr,
        a.tags_addr,
        PAGE,
        len(dt),
    )
    hdr += b"\0" * 4 + b"\0" * 16 + a.cmdline.encode().ljust(512, b"\0")
    hdr += sha.digest().ljust(32, b"\0") + b"\0" * 1024
    img = pad(hdr) + pad(kernel) + pad(ramdisk) + pad(dt)
    if a.empty_page:
        img += b"\0" * PAGE
    # A whole number of 4 KiB blocks, which some USB setups need to pass the
    # last part of a fastboot download on. The bootloader stops at the sizes
    # in the header.
    img += b"\0" * (-len(img) % 4096)
    if a.max_size and len(img) > a.max_size:
        p.error(f"the image has {len(img)} bytes, {a.max_size} fit the partition")
    with open(a.output, "wb") as f:
        f.write(img)


if __name__ == "__main__":
    main()
