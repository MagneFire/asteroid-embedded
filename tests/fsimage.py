#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.11"
# dependencies = []
# ///
"""The parser test's ext2 and ext4 volumes: the files in tests/data/small-fs/<type>
plus the large and repetitive ones made here, through mke2fs -d with fixed ids,
owners and times, so the same tree gives the same image wherever it is built."""

import argparse, os, shutil, subprocess, sys

EPOCH = 1793396012
FS = {
    "ext2": dict(
        blocks=1024,
        features="ext_attr,resize_inode,dir_index,filetype,sparse_super,large_file",
        uuid="52bbc93c-f9bb-4f52-9c8f-ddc5e420be9a",
        hash_seed="f21fe836-3ba0-4a6b-bd65-96deef2da03a",
        args=[],
    ),
    "ext4": dict(
        blocks=512,
        features="ext_attr,resize_inode,dir_index,filetype,extent,64bit,flex_bg,sparse_super,"
        "large_file,huge_file,dir_nlink,extra_isize",
        uuid="42b4ce18-8092-4c38-9dbb-c459babf3bac",
        hash_seed="d8e41260-d9ed-43e2-b271-236e41c5492d",
        args=["-L", "test", "-G", "16"],
    ),
}


def write(path, data):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "wb") as f:
        f.write(data)


def extra_ext2(root):
    # 300 KiB of 1 KiB blocks reach the double indirect block; parser_test.c's big_byte().
    write(f"{root}/big.bin", bytes((i * 7 + i // 1024) & 0xFF for i in range(300 * 1024)))


def extra_ext4(root):
    for i in range(1, 61):
        write(f"{root}/dir/file-with-a-longer-name-{i}", b"%d\n" % i)
    write(f"{root}/usr/share/big.txt", b"".join(b"line %05d of big.txt\n" % i for i in range(1270)))
    os.symlink("../etc/asteroid/machine.conf", f"{root}/usr/link")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--mke2fs", default="mke2fs")
    p.add_argument("type", choices=FS)
    p.add_argument("src", help="the committed files")
    p.add_argument("out")
    a = p.parse_args()
    fs = FS[a.type]
    root = a.out + ".d"
    shutil.rmtree(root, ignore_errors=True)
    shutil.copytree(a.src, root)
    {"ext2": extra_ext2, "ext4": extra_ext4}[a.type](root)
    fields = ("uid 0", "gid 0", f"atime @{EPOCH}", f"mtime @{EPOCH}", f"ctime @{EPOCH}")
    paths = ["/"] + [
        "/" + os.path.relpath(os.path.join(d, name), root)
        for d, dirs, files in os.walk(root)
        for name in dirs + files
    ]
    fixes = "".join(f"sif {p} {f}\n" for p in paths for f in fields)
    if os.path.exists(a.out):
        os.remove(a.out)
    env = dict(os.environ, E2FSPROGS_FAKE_TIME=str(EPOCH))
    subprocess.run(
        [a.mke2fs, "-q", "-F", "-t", a.type, "-b", "1024", "-I", "256", "-N", "128",
         *fs["args"], "-O", "none," + fs["features"], "-U", fs["uuid"],
         "-E", f"hash_seed={fs['hash_seed']},root_owner=0:0", "-d", root, a.out, str(fs["blocks"])],
        env=env, check=True,
    )  # fmt: skip
    debugfs = os.path.join(os.path.dirname(a.mke2fs), "debugfs")
    r = subprocess.run([debugfs, "-w", "-f", "-", a.out], input=fixes, env=env, text=True,
                       capture_output=True)  # fmt: skip
    # debugfs exits with 0 whatever its commands did, and names itself on stderr.
    errors = [line for line in r.stderr.splitlines() if not line.startswith("debugfs ")]
    if r.returncode or errors:
        sys.exit("\n".join([f"{debugfs} failed"] + errors))
    shutil.rmtree(root)


if __name__ == "__main__":
    main()
