#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.11"
# dependencies = []
# ///
"""Run a script of console commands against the simulator, headless.

A script line is a console command, `wait <ms>`, `shot <name> <hash>`,
which saves the screen as <name>.png in the output directory and compares
the hash of its pixels, or `expect <text>`, which the output of the
command before it must contain. --update writes the hashes taken into the
script. Each script runs in a simulator of its own."""

import argparse, hashlib, os, selectors, shutil, struct, subprocess, sys, tempfile, time, zlib

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")


def read_png(path):
    with open(path, "rb") as f:
        data = f.read()
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError(path + ": not a PNG")
    pos, idat = 8, b""
    w = h = 0
    while pos < len(data):
        n, kind = struct.unpack(">I4s", data[pos : pos + 8])
        body = data[pos + 8 : pos + 8 + n]
        if kind == b"IHDR":
            w, h, depth, colour = struct.unpack(">IIBB", body[:10])
            if depth != 8 or colour != 2:
                raise ValueError(path + ": only 8-bit RGB")
        elif kind == b"IDAT":
            idat += body
        pos += 12 + n
    raw = zlib.decompress(idat)
    row = 1 + w * 3
    if any(raw[y * row] for y in range(h)):
        raise ValueError(path + ": only unfiltered rows")
    return w, h, b"".join(raw[y * row + 1 : (y + 1) * row] for y in range(h))


def pixel_hash(path):
    w, h, pixels = read_png(path)
    return hashlib.sha256(struct.pack(">II", w, h) + pixels).hexdigest()[:16]


class Sim:
    def __init__(self, binary, state, args, log):
        self.p = subprocess.Popen(
            [binary, "--headless", "--adb", "0", "--state", state, *args],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=log,
            bufsize=0,
        )
        self.n = 0
        self.buf = b""
        self.sel = selectors.DefaultSelector()
        self.sel.register(self.p.stdout, selectors.EVENT_READ)

    def readline(self, deadline):
        """A line of output, or None at the deadline or the end."""
        while b"\n" not in self.buf:
            left = deadline - time.time()
            if left <= 0 or not self.sel.select(left):
                return None
            data = os.read(self.p.stdout.fileno(), 65536)
            if not data:
                return None
            self.buf += data
        line, self.buf = self.buf.split(b"\n", 1)
        return line.decode(errors="replace") + "\n"

    def run(self, command, timeout=10):
        self.n += 1
        mark = "@@done %d" % self.n
        self.p.stdin.write((command + "\necho " + mark + "\n").encode())
        out, deadline = [], time.time() + timeout
        while True:
            line = self.readline(deadline)
            if line is None:
                break
            if line.strip() == mark:
                return "".join(out)
            out.append(line)
        raise RuntimeError("no answer to %r: %s" % (command, "".join(out)))

    def close(self):
        self.p.stdin.close()
        self.p.terminate()
        self.p.wait(5)


def run_script(a, script, failed):
    state = tempfile.mkdtemp(prefix="asteroid-sim-")
    log_path = os.path.join(a.out, os.path.splitext(os.path.basename(script))[0] + ".log")
    lines = open(script).read().splitlines(keepends=True)
    out = ""
    with open(log_path, "w") as log:
        sim = Sim(a.sim, state, a.sim_args.split(), log)
        try:
            for no, text in enumerate(lines, 1):
                line = text.split("#", 1)[0].strip()
                if not line:
                    continue
                word, _, rest = line.partition(" ")
                if word == "wait":
                    time.sleep(int(rest) / 1000)
                elif word == "expect":
                    if rest not in out:
                        failed.append("%s:%d" % (os.path.basename(script), no))
                        print("%s:%d: expected %r in %r" % (script, no, rest, out.strip()))
                    else:
                        print("%s:%d: ok" % (os.path.basename(script), no))
                elif word == "shot":
                    name, _, want = rest.partition(" ")
                    sim.run("shot")
                    taken = os.path.join(a.out, name + ".png")
                    shutil.copy(os.path.join(state, "screen.png"), taken)
                    got = pixel_hash(taken)
                    if a.update:
                        lines[no - 1] = "shot %s %s\n" % (name, got)
                        print("%s: %s" % (name, "ok" if got == want else "updated"))
                    elif got != want:
                        failed.append(name)
                        print("%s: differs, %s" % (name, got))
                    else:
                        print("%s: ok" % name)
                else:
                    out = sim.run(line)
                    if out.startswith("unknown command") or out.startswith("usage:"):
                        sys.exit("%s:%d: %s" % (script, no, out.strip()))
        finally:
            sim.close()
            shutil.rmtree(state, ignore_errors=True)
    if a.update:
        with open(script, "w") as f:
            f.writelines(lines)


def main():
    p = argparse.ArgumentParser()
    p.add_argument(
        "script",
        nargs="*",
        default=[
            os.path.join(ROOT, "tests", "sim", n)
            for n in ("screens.txt", "state.txt", "cinema.txt")
        ],
    )
    p.add_argument("--sim", default=os.path.join(ROOT, "build", "sim", "asteroid-sim"))
    p.add_argument("--out", default=os.path.join(ROOT, "build", "sim", "check"))
    p.add_argument("--update", action="store_true", help="write the hashes taken into the script")
    p.add_argument(
        "--sim-args", default="", help="more options for the simulator, as --size 320x320 --round"
    )
    a = p.parse_args()
    shutil.rmtree(a.out, ignore_errors=True)
    os.makedirs(a.out)
    failed = []
    for script in a.script:
        run_script(a, script, failed)
    if failed:
        sys.exit(
            "%d checks failed: %s; screens taken in %s, logs there too"
            % (len(failed), " ".join(failed), a.out)
        )


if __name__ == "__main__":
    main()
