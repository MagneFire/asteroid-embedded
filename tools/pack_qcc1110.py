#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.11"
# dependencies = []
# ///
"""Pack the QCC1110's firmware as its loader takes it.

pack_qcc1110.py ELF PREFIX [--keys DIR] [--openssl PATH] writes
PREFIX.b02, the ELF file with its checksum set, PREFIX.mdt, the outer ELF
header with the hashes, signature and certificates, and both compressed
with zlib as .z. The certificates are signed by keys made in DIR when it
has none, which stay there.
"""

import argparse
import hashlib
import pathlib
import struct
import subprocess
import sys
import tempfile
import zlib

CHECKSUM_ADDRESS = 0xFFDC
CHECKSUM_TARGET = 0x600DDEED

SW_ID = 0x26
HW_ID = 0
OEM_ID = 0
MODEL_ID = 0
DEBUG = 2

IMAGE_ADDRESS = 0x80000000
HASH_OFFSET = 0x1000
IMAGE_OFFSET = 0x3000
HASH_MEMORY_SIZE = 0x2000
PAGE = 0x1000
HASH_HEADER_SIZE = 40
HASH_TABLE_SIZE = 3 * 32
SIGNATURE_SIZE = 0x100
CHAIN_SIZE = 0x1800

ELF_HEADER_SIZE = 52
PROGRAM_HEADER_SIZE = 32
PT_LOAD = 1
FLAGS_HEADER = 0x07000000
FLAGS_HASH = 0x02200000
FLAGS_IMAGE = 0x08000000

ROOT_EXTENSIONS = """basicConstraints=critical,CA:TRUE
keyUsage=critical,keyCertSign,cRLSign
subjectKeyIdentifier=hash
"""
CA_EXTENSIONS = """basicConstraints=critical,CA:TRUE,pathlen:1
keyUsage=critical,keyCertSign,cRLSign
subjectKeyIdentifier=hash
authorityKeyIdentifier=keyid
"""
LEAF_EXTENSIONS = """basicConstraints=CA:FALSE
keyUsage=digitalSignature
extendedKeyUsage=codeSigning
authorityKeyIdentifier=keyid
"""


def sha256(data):
    return hashlib.sha256(data).digest()


def load_segments(image):
    """The file offset, size and address of each segment with data."""
    if image[:4] != b"\x7fELF":
        raise ValueError("not an ELF file")
    (headers_at,) = struct.unpack_from("<I", image, 28)
    size, count = struct.unpack_from("<HH", image, 42)
    segments = []
    for i in range(count):
        header = struct.unpack_from("<8I", image, headers_at + i * size)
        kind, offset, address, _, file_size = header[:5]
        if kind == PT_LOAD and file_size:
            segments.append((offset, file_size, address))
    return segments


def checksum(image):
    """The sum of the segments' little-endian words."""
    total = 0
    for offset, size, _ in load_segments(image):
        data = image[offset : offset + size]
        data += bytes(-len(data) % 4)
        total += sum(struct.unpack(f"<{len(data) // 4}I", data))
    return total & 0xFFFFFFFF


def set_checksum(image):
    """Set the image's checksum word so that the sum is what the ROM wants."""
    for offset, size, address in load_segments(image):
        if address <= CHECKSUM_ADDRESS and CHECKSUM_ADDRESS + 4 <= address + size:
            word_offset = offset + CHECKSUM_ADDRESS - address
            break
    else:
        raise ValueError(f"no segment has data at {CHECKSUM_ADDRESS:#x}")
    patched = bytearray(image)
    struct.pack_into("<I", patched, word_offset, 0)
    word = (CHECKSUM_TARGET - checksum(bytes(patched))) & 0xFFFFFFFF
    struct.pack_into("<I", patched, word_offset, word)
    return bytes(patched)


def outer_header(image_size):
    """The outer ELF header and where the hash segment goes in memory."""
    hash_address = IMAGE_ADDRESS + (image_size + PAGE - 1) // PAGE * PAGE
    hash_size = HASH_HEADER_SIZE + HASH_TABLE_SIZE + SIGNATURE_SIZE + CHAIN_SIZE
    header = b"\x7fELF" + bytes([1, 1, 1, 3]) + bytes(8)
    header += struct.pack(
        "<HHIIIIIHHHHHH",
        *(2, 40, 1, IMAGE_ADDRESS, ELF_HEADER_SIZE, 0, 0x05000000),
        *(ELF_HEADER_SIZE, PROGRAM_HEADER_SIZE, 3, 40, 0, 0),
    )
    headers_size = ELF_HEADER_SIZE + 3 * PROGRAM_HEADER_SIZE
    header += struct.pack("<8I", 0, 0, 0, 0, headers_size, 0, FLAGS_HEADER, 0)
    header += struct.pack(
        "<8I",
        *(0, HASH_OFFSET, hash_address, hash_address),
        *(hash_size, HASH_MEMORY_SIZE, FLAGS_HASH, PAGE),
    )
    header += struct.pack(
        "<8I", PT_LOAD, IMAGE_OFFSET, 0, IMAGE_ADDRESS, image_size, image_size, FLAGS_IMAGE, 0
    )
    return header, hash_address


def hash_table(header, image, hash_address):
    table_at = hash_address + HASH_HEADER_SIZE
    signature_at = table_at + HASH_TABLE_SIZE
    fields = struct.pack(
        "<10I",
        *(0, 3, 0, table_at, HASH_TABLE_SIZE + SIGNATURE_SIZE + CHAIN_SIZE, HASH_TABLE_SIZE),
        *(signature_at, SIGNATURE_SIZE, signature_at + SIGNATURE_SIZE, CHAIN_SIZE),
    )
    # The hash segment's own entry stays empty.
    return fields + sha256(header) + bytes(32) + sha256(image)


def signed_value(table):
    """What the signature is over: the hash, keyed with the IDs as in an HMAC."""
    inner = bytes(byte ^ 0x36 for byte in struct.pack(">Q", SW_ID))
    outer = bytes(byte ^ 0x5C for byte in struct.pack(">Q", HW_ID))
    return sha256(outer + sha256(inner + sha256(table)))


def run_openssl(openssl, *arguments):
    done = subprocess.run([openssl, *map(str, arguments)], capture_output=True)
    if done.returncode:
        sys.exit(f"openssl {arguments[0]}: {done.stderr.decode(errors='replace')}")
    return done.stdout


def make_keys(openssl, keys, table_size):
    place = "/C=US/ST=California/L=San Diego/O=Asteroid"
    leaf = (
        "/C=US/CN=Asteroid Test User/L=San Diego/O=Asteroid/ST=California"
        f"/OU=01 {SW_ID:016X} SW_ID/OU=02 {HW_ID:016X} HW_ID"
        f"/OU=04 {OEM_ID:04X} OEM_ID/OU=05 {table_size:08X} SW_SIZE"
        f"/OU=06 {MODEL_ID:04X} MODEL_ID/OU=07 0001 SHA256"
        f"/OU=03 {DEBUG:016X} DEBUG"
    )
    chain = [
        ("root", "root", place + "/CN=ASTEROID TEST ROOT", ROOT_EXTENSIONS),
        ("ca", "root", place + "/CN=ASTEROID TEST CA", CA_EXTENSIONS),
        ("leaf", "ca", leaf, LEAF_EXTENSIONS),
    ]
    keys.mkdir(parents=True, exist_ok=True)
    for serial, (name, issuer, subject, extensions) in enumerate(chain, start=1):
        key, request = keys / f"{name}.key", keys / f"{name}.csr"
        (keys / f"{name}.ext").write_text(extensions)
        run_openssl(openssl, "genrsa", "-out", key, "2048")
        run_openssl(
            openssl, "req", "-new", "-key", key, "-subj", subject, "-sha256", "-out", request
        )
        if name == issuer:
            signer = ["-signkey", key]
        else:
            signer = ["-CA", keys / f"{issuer}.pem", "-CAkey", keys / f"{issuer}.key"]
        run_openssl(
            openssl,
            *("x509", "-req", "-in", request, *signer, "-sha256", "-set_serial", serial),
            *("-days", "7300", "-extfile", keys / f"{name}.ext", "-out", keys / f"{name}.pem"),
        )


def sign(openssl, key, value):
    with tempfile.TemporaryDirectory() as scratch:
        message = pathlib.Path(scratch, "message")
        message.write_bytes(value)
        return run_openssl(
            openssl,
            *("pkeyutl", "-sign", "-inkey", key, "-pkeyopt", "rsa_padding_mode:pkcs1"),
            *("-in", message),
        )


def pack(elf, keys, openssl="openssl"):
    """The .mdt and the .b02 for an ELF file."""
    image = set_checksum(elf)
    header, hash_address = outer_header(len(image))
    table = hash_table(header, image, hash_address)
    if not (keys / "leaf.pem").exists():
        make_keys(openssl, keys, len(table))
    signature = sign(openssl, keys / "leaf.key", signed_value(table))
    chain = b"".join(
        run_openssl(openssl, "x509", "-in", keys / f"{name}.pem", "-outform", "der")
        for name in ("leaf", "ca", "root")
    )
    if len(signature) != SIGNATURE_SIZE or len(chain) > CHAIN_SIZE:
        raise ValueError("the signature or the certificates have the wrong size")
    return header + table + signature + chain.ljust(CHAIN_SIZE, b"\xff"), image


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("elf", type=pathlib.Path)
    parser.add_argument("prefix")
    parser.add_argument("--keys", type=pathlib.Path, default=pathlib.Path("keys"))
    parser.add_argument("--openssl", default="openssl")
    options = parser.parse_args()
    try:
        mdt, image = pack(options.elf.read_bytes(), options.keys, options.openssl)
    except ValueError as error:
        sys.exit(f"{options.elf}: {error}")
    for suffix, data in ((".mdt", mdt), (".b02", image)):
        pathlib.Path(options.prefix + suffix).write_bytes(data)
        compressed = zlib.compress(data, 9)
        pathlib.Path(options.prefix + suffix + ".z").write_bytes(compressed)
        print(f"{options.prefix}{suffix}: {len(data)} bytes, {len(compressed)} compressed")


if __name__ == "__main__":
    main()
