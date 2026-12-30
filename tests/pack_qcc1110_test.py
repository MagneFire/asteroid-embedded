#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.11"
# dependencies = []
# ///
"""The QCC1110's firmware as packed for its loader: the checksum over the
segments' words, the outer header with its hashes, and the signature."""

import hashlib, os, pathlib, shutil, struct, subprocess, sys, tempfile, zlib

sys.dont_write_bytecode = True
TOOLS = os.path.join(os.path.dirname(__file__), "..", "tools")
sys.path.insert(0, TOOLS)
import pack_qcc1110  # noqa: E402

OPENSSL = shutil.which("openssl")
CODE_SIZE = 0x10000


def make_elf(code, address=0):
    """One segment with data and one without, as the linker script has them."""
    header = b"\x7fELF" + bytes([1, 1, 1]) + bytes(9)
    header += struct.pack("<HHIIIIIHHHHHH", 2, 40, 1, 0, 52, 0, 0, 52, 32, 2, 40, 0, 0)
    header += struct.pack("<8I", 1, 116, address, address, len(code), len(code), 5, 4)
    header += struct.pack("<8I", 1, 0, 0x10100, 0x10100, 0, 0x3000, 6, 4)
    return header + code


def word_sum(data):
    data += bytes(-len(data) % 4)
    return sum(struct.unpack(f"<{len(data) // 4}I", data)) & 0xFFFFFFFF


def check_checksum():
    code = bytearray(os.urandom(CODE_SIZE))
    image = pack_qcc1110.set_checksum(make_elf(bytes(code)))
    assert word_sum(image[116:]) == 0x600DDEED
    # Only that word changes, and packing twice changes nothing.
    code[0xFFDC:0xFFE0] = image[116 + 0xFFDC : 116 + 0xFFE0]
    assert image == make_elf(bytes(code))
    assert pack_qcc1110.set_checksum(image) == image
    # A size that is not whole words is padded for the sum.
    odd = pack_qcc1110.set_checksum(make_elf(bytes(code) + b"\x01\x02"))
    assert word_sum(odd[116:]) == 0x600DDEED
    for bad in (make_elf(bytes(0xFFDC)), make_elf(bytes(64), 0x10000), b"MZ" + bytes(100)):
        try:
            pack_qcc1110.set_checksum(bad)
        except ValueError:
            continue
        raise AssertionError("an image without its checksum word was taken")


def check_headers(mdt, image):
    assert len(mdt) == 6684
    segments = [struct.unpack_from("<8I", mdt, 52 + 32 * i) for i in range(3)]
    assert segments[0][4] == 148 and segments[0][6] == 0x07000000
    size = segments[1][4]
    assert 148 + size == len(mdt) and segments[1][6] == 0x02200000
    assert segments[2][0] == 1 and segments[2][3] == 0x80000000
    assert segments[2][4] == segments[2][5] == len(image)
    assert segments[1][3] >= 0x80000000 + len(image) and segments[1][3] % 0x1000 == 0
    fields = struct.unpack_from("<10I", mdt, 148)
    assert fields[1] == 3 and fields[5:10:2] == (96, 256, 0x1800)
    assert fields[3] == segments[1][3] + 40 and fields[4] == size - 40
    hashes = mdt[188 : 188 + 96]
    assert hashes[:32] == hashlib.sha256(mdt[:148]).digest()
    assert hashes[32:64] == bytes(32)
    assert hashes[64:] == hashlib.sha256(image).digest()


def check_signature(mdt, keys):
    table, signature, chain = mdt[148:284], mdt[284:540], mdt[540:]
    done = subprocess.run(
        [OPENSSL, "pkeyutl", "-verifyrecover", "-inkey", keys / "leaf.key"],
        input=signature,
        capture_output=True,
        check=True,
    )
    assert done.stdout == pack_qcc1110.signed_value(table)
    for _ in range(3):
        assert chain[:2] == b"\x30\x82"
        chain = chain[4 + int.from_bytes(chain[2:4]) :]
    assert chain.strip(b"\xff") == b""
    text = subprocess.run(
        [OPENSSL, "x509", "-in", keys / "leaf.pem", "-noout", "-subject"],
        capture_output=True,
        check=True,
        text=True,
    ).stdout
    assert "0000000000000026 SW_ID" in text and "00000088 SW_SIZE" in text


def check_files(folder):
    elf = folder / "firmware.elf"
    elf.write_bytes(make_elf(bytes(CODE_SIZE)))
    command = [sys.executable, os.path.join(TOOLS, "pack_qcc1110.py"), elf, folder / "bg"]
    command += ["--keys", folder / "keys", "--openssl", OPENSSL]
    subprocess.run(command, check=True, capture_output=True)
    mdt, image = (folder / "bg.mdt").read_bytes(), (folder / "bg.b02").read_bytes()
    check_headers(mdt, image)
    check_signature(mdt, folder / "keys")
    assert zlib.decompress((folder / "bg.mdt.z").read_bytes()) == mdt
    assert zlib.decompress((folder / "bg.b02.z").read_bytes()) == image
    # The same keys give the same files.
    subprocess.run(command, check=True, capture_output=True)
    assert (folder / "bg.mdt").read_bytes() == mdt


assert OPENSSL, "needs openssl"
check_checksum()
with tempfile.TemporaryDirectory() as scratch:
    check_files(pathlib.Path(scratch))
print("pack_qcc1110_test: ok")
