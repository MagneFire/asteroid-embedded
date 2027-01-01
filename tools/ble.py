#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.11"
# dependencies = ["bleak==3.0.2", "bsdiff4==1.4.4"]
# ///
"""The console, log, screenshots, files and updates of a watch over Bluetooth."""

import argparse, asyncio, contextlib, glob, os, re, struct, sys, time, zlib

sys.dont_write_bytecode = True
import run  # noqa: E402


def uuid(short):
    return "0000%04x-0000-0000-0000-00a57e401d05" % short


ADVERTISED = uuid(0x0000)
# src/bt/gatt.c
SHOT_SERVICE, SHOT_REQUEST, SHOT_DATA = uuid(0x6071), uuid(0x6001), uuid(0x6002)
# src/bt/gatt_console.c
CONSOLE_SERVICE = uuid(0xD071)
CONSOLE_INPUT, CONSOLE_OUTPUT, CONSOLE_EXEC = uuid(0xD001), uuid(0xD002), uuid(0xD003)
EXEC_DONE = 0
LINE_MAX = 127
# src/bt/gatt_file.c
FILE_SERVICE, FILE_CONTROL, FILE_DATA = uuid(0xE071), uuid(0xE001), uuid(0xE002)
OPEN, FINISH, ABORT, READ, PROGRESS, OPEN_GZIP, OPEN_DELTA, BASE = range(1, 9)
OK, E_REQUEST, E_NOT_FOUND, E_BUSY, E_SIZE, E_INCOMPLETE = range(6)
E_CHECKSUM, E_GAP, E_GZIP, E_DELTA, E_BASE = range(6, 11)
ERRORS = {
    E_REQUEST: "the watch does not understand the request",
    E_NOT_FOUND: "no such file",
    E_BUSY: "the file is in use, or there is no room for one more",
    E_SIZE: "the file is too large",
    E_INCOMPLETE: "the file is incomplete",
    E_CHECKSUM: "wrong checksum",
    E_GZIP: "the file does not unpack",
    E_DELTA: "the delta does not make the file",
    E_BASE: "the watch has another image installed",
}
ACK_SIZE = 2048
VALUE_MAX = 244

SCAN_S = 30
REPLY_S = 10
# Reading, unpacking or checking a whole image.
IMAGE_S = 30
STALL_S = 3
WRITE_READY_S = 0.1
SHOT_S = 20
TRIES = 5
BOOT_IMAGE = "/boot.img"
CACHE_COUNT = 10
CACHE_SIZE = 100_000_000
BASE_HELP = "only send the differences to this installed image"


class LinkLost(Exception):
    pass


class Refused(Exception):
    pass


class Watch:
    def __init__(self, client, errors=()):
        self.client = client
        self.errors = errors
        self.values = asyncio.Queue()
        self.subscribed = set()
        self.lost = False

    def disconnected(self, _=None):
        self.lost = True
        self.values.put_nowait(None)

    @contextlib.contextmanager
    def translated(self):
        try:
            yield
        except self.errors as error:
            if self.lost or not self.client.is_connected:
                raise LinkLost(str(error)) from error
            raise Refused(str(error)) from error

    def find(self, char):
        found = self.client.services.get_characteristic(char)
        if not found:
            raise Refused(
                "the watch does not support this over Bluetooth; if it was updated, pair it again"
            )
        return found

    async def subscribe(self, *chars):
        for char in chars:
            if char in self.subscribed:
                continue
            found = self.find(char)
            with self.translated():
                await self.client.start_notify(
                    found,
                    lambda _, data, char=char: self.values.put_nowait((char, bytes(data))),
                )
            self.subscribed.add(char)

    async def next(self, timeout=None):
        value = await asyncio.wait_for(self.values.get(), timeout)
        if value is None:
            self.values.put_nowait(None)
            raise LinkLost
        return value

    def value_size(self, char):
        return min(self.find(char).max_write_without_response_size, VALUE_MAX)

    async def write(self, char, data):
        with self.translated():
            await self.client.write_gatt_char(self.find(char), data, response=True)

    async def write_fast(self, char, data):
        """macOS drops what is written while its queue is full, and bleak does not wait for it."""
        found = self.find(char)
        if sys.platform == "darwin":
            peripheral = found.obj.service().peripheral()
            deadline = time.monotonic() + WRITE_READY_S
            while not peripheral.canSendWriteWithoutResponse() and time.monotonic() < deadline:
                if self.lost:
                    raise LinkLost
                await asyncio.sleep(0.002)
        with self.translated():
            await self.client.write_gatt_char(found, data, response=False)


@contextlib.asynccontextmanager
async def connect(name, timeout=SCAN_S):
    from bleak import BleakClient, BleakScanner
    from bleak.exc import BleakError

    def matches(device, advert):
        names = (None, advert.local_name, device.name)
        return ADVERTISED in advert.service_uuids and name in names

    device = await BleakScanner.find_device_by_filter(matches, timeout=timeout)
    if not device:
        raise LinkLost(
            "%s not found in %g s; wake it, disconnect its phone or use a longer --timeout"
            % (name or "watch", timeout)
        )
    client = BleakClient(
        device,
        disconnected_callback=lambda _: watch.disconnected(),
        services=[SHOT_SERVICE, CONSOLE_SERVICE, FILE_SERVICE],
    )
    watch = Watch(client, (BleakError, OSError))
    try:
        await client.connect()
    except (BleakError, TimeoutError) as error:
        raise LinkLost("connection failed: %s" % (error or "timeout")) from error
    try:
        yield watch
    finally:
        with contextlib.suppress(BleakError, TimeoutError):
            await client.disconnect()


async def execute(watch, command, write=lambda data: None):
    line = command.encode()
    if not line or len(line) > LINE_MAX:
        raise Refused("a command has 1 to %d bytes" % LINE_MAX)
    await watch.subscribe(CONSOLE_OUTPUT, CONSOLE_EXEC)
    await watch.write(CONSOLE_EXEC, line)
    output = b""
    while True:
        char, data = await watch.next()
        if char == CONSOLE_OUTPUT:
            output += data
            write(data)
        elif char == CONSOLE_EXEC:
            if data[0] != EXEC_DONE:
                raise Refused("another command is running")
            return output.decode("utf-8", "replace")


def write_out(data):
    sys.stdout.buffer.write(data)
    sys.stdout.buffer.flush()


async def type_text(watch, data):
    size = watch.value_size(CONSOLE_INPUT)
    for start in range(0, len(data), size):
        # Refused while the watch has yet to take what was typed before.
        for left in reversed(range(20)):
            try:
                await watch.write(CONSOLE_INPUT, data[start : start + size])
                break
            except Refused:
                if not left:
                    raise
                await asyncio.sleep(0.1)


async def shell(watch):
    import termios, tty

    if not sys.stdin.isatty():
        raise Refused("shell needs a terminal, use exec for a single command")
    await watch.subscribe(CONSOLE_OUTPUT)
    typed = asyncio.Queue()

    async def send():
        await type_text(watch, b"\r")
        while (data := await typed.get()) and b"\x04" not in data:
            while not typed.empty():
                data += typed.get_nowait()
            await type_text(watch, data)

    async def receive():
        while True:
            write_out((await watch.next())[1])

    print("ctrl-D to leave", file=sys.stderr)
    terminal = sys.stdin.fileno()
    before = termios.tcgetattr(terminal)
    loop = asyncio.get_running_loop()
    tasks = [asyncio.create_task(send()), asyncio.create_task(receive())]
    try:
        tty.setraw(terminal)
        loop.add_reader(terminal, lambda: typed.put_nowait(os.read(terminal, 256)))
        done, _ = await asyncio.wait(tasks, return_when=asyncio.FIRST_COMPLETED)
    finally:
        loop.remove_reader(terminal)
        termios.tcsetattr(terminal, termios.TCSADRAIN, before)
        print()
        for task in tasks:
            task.cancel()
        await asyncio.gather(*tasks, return_exceptions=True)
    for task in done:
        task.result()


async def show_log(watch, lines):
    text = await execute(watch, "log %d" % lines, write_out)
    previous = re.findall(r"previous boot ended with:\n(.*?)\n\n", text, re.S)
    if previous:
        run.symbolize(previous[-1])


async def show_crash(watch):
    run.symbolize(await execute(watch, "crash", write_out))


async def screenshot(watch):
    await watch.subscribe(SHOT_DATA)
    await watch.write(SHOT_REQUEST, b"\1")
    data = b""
    try:
        _, size = await watch.next(SHOT_S)
        if len(size) != 4:
            raise Refused("the watch has no screenshot")
        while len(data) < struct.unpack("<I", size)[0]:
            data += (await watch.next(SHOT_S))[1]
    except TimeoutError as error:
        raise Refused("the screenshot stopped after %d bytes" % len(data)) from error
    return data


async def request(watch, code, data=b"", timeout=REPLY_S):
    await watch.write(FILE_CONTROL, bytes([code]) + data)
    while True:
        char, reply = await watch.next(timeout)
        if char == FILE_CONTROL and reply[0] == code:
            return struct.unpack("<xBII", reply)


def check(status, name):
    if status:
        raise Refused("%s: %s" % (name, ERRORS.get(status, "error %d" % status)))


class Meter:
    def __init__(self, what, total):
        self.what, self.total = what, total
        self.start = None
        self.shown_t = 0

    def show(self, done):
        now = time.monotonic()
        if self.start is None:
            self.start = (now, done)
        if not sys.stderr.isatty() or (now - self.shown_t < 0.2 and done < self.total):
            return
        self.shown_t = now
        rate = (done - self.start[1]) / max(now - self.start[0], 0.001) / 1000
        percent = 100 * done // max(self.total, 1)
        end = "\n" if done == self.total else ""
        text = "\r%s: %3d%% of %d bytes, %.1f kB/s " % (self.what, percent, self.total, rate)
        print(text, end=end, file=sys.stderr, flush=True)


class Tries:
    def __init__(self):
        self.reached, self.left = -1, TRIES

    def again(self, reached, error):
        self.left = TRIES if reached > self.reached else self.left - 1
        self.reached = max(reached, self.reached)
        if not self.left:
            raise error


def deflate(data, wbits):
    packer = zlib.compressobj(9, zlib.DEFLATED, wbits)
    return packer.compress(data) + packer.flush()


def make_delta(base, data):
    """The deflated format of src/lib/delta.h."""
    from bsdiff4 import core, format

    control, added, copied = core.diff(base, data)
    parts, add_at, copy_at = [], 0, 0
    for add_len, copy_len, seek in format.unpack_control_block(control):
        parts.append(struct.pack("<IIi", add_len, copy_len, seek))
        parts.append(added[add_at : add_at + add_len])
        parts.append(copied[copy_at : copy_at + copy_len])
        add_at += add_len
        copy_at += copy_len
    return deflate(b"".join(parts), -zlib.MAX_WBITS)


class Upload:
    def __init__(self, name, data, gzip=False):
        self.name, self.data = name, data
        self.crc = zlib.crc32(data)
        # Request code, extra values and body, with the preferred one last.
        self.ways = [(OPEN, b"", data)]
        self.meter = Meter(name, len(data))
        self.reached = 0
        if gzip:
            self.add_way(OPEN_GZIP, deflate(data, 16 + zlib.MAX_WBITS))

    def add_way(self, code, body, *values):
        if len(body) < len(self.body):
            values = struct.pack("<%dI" % (1 + len(values)), len(body), *values)
            self.ways.append((code, values, body))
            self.meter = Meter(self.name, len(body))

    def add_base(self, base):
        self.add_way(OPEN_DELTA, make_delta(base, self.data), len(base), zlib.crc32(base))

    def next_way(self, status):
        code = self.ways.pop()[0]
        if code == OPEN_DELTA:
            print("no delta: %s" % ERRORS.get(status, "error %d" % status), file=sys.stderr)
        self.meter = Meter(self.name, len(self.body))
        self.reached = 0

    @property
    def body(self):
        return self.ways[-1][2]

    async def is_there(self, watch):
        """Reading a file from its end sends nothing."""
        data = struct.pack("<I", len(self.data)) + self.name.encode()
        return await request(watch, READ, data) == (OK, len(self.data), self.crc)

    async def open(self, watch):
        file = struct.pack("<II", len(self.data), self.crc)
        while True:
            code, values, _ = self.ways[-1]
            data = file + values + self.name.encode()
            status, offset, window = await request(watch, code, data, IMAGE_S)
            # The watch needs room for both.
            if not status or not (code == OPEN_DELTA or code == OPEN_GZIP and status == E_SIZE):
                check(status, self.name)
                return offset, window
            self.next_way(status)

    async def send(self, watch):
        await watch.subscribe(FILE_CONTROL, FILE_DATA)
        if not await self.is_there(watch):
            await self.send_body(watch)

    async def send_body(self, watch):
        piece = watch.value_size(FILE_DATA) - 4
        tries = Tries()
        acknowledged, window = await self.open(watch)
        sent = acknowledged
        while acknowledged < len(self.body):
            self.reached = acknowledged
            self.meter.show(acknowledged)
            while (
                watch.values.empty()
                and sent < len(self.body)
                and sent + piece <= acknowledged + window
            ):
                data = self.body[sent : sent + piece]
                await watch.write_fast(FILE_DATA, struct.pack("<I", sent) + data)
                sent += len(data)
            try:
                char, value = await watch.next(STALL_S)
            except TimeoutError:
                # The end of what was sent is lost, or the progress.
                tries.again(acknowledged, Refused("%s: the watch takes no more" % self.name))
                acknowledged, _ = await self.open(watch)
                sent = acknowledged
                continue
            if char != FILE_CONTROL or value[0] != PROGRESS:
                continue
            status, offset, _ = struct.unpack("<xBII", value)
            acknowledged = offset
            if status == E_GAP:
                sent = offset
                window = max(window // 2, ACK_SIZE + piece)
        self.reached = len(self.body)
        self.meter.show(self.reached)
        status, _, _ = await request(watch, FINISH, timeout=IMAGE_S)
        if status and self.ways[-1][0] == OPEN_DELTA:
            self.next_way(status)
            await self.send_body(watch)
        else:
            check(status, self.name)


class Download:
    def __init__(self, name):
        self.name = name
        self.data = bytearray()
        self.expected = None

    @property
    def reached(self):
        return len(self.data)

    async def open(self, watch):
        async def ask():
            data = struct.pack("<I", len(self.data)) + self.name.encode()
            status, size, crc = await request(watch, READ, data)
            return status, (size, crc)

        status, found = await ask()
        if self.data and (status or found != self.expected):
            # Another file by now.
            self.data.clear()
            status, found = await ask()
        check(status, self.name)
        self.expected = found

    async def receive(self, watch):
        await watch.subscribe(FILE_CONTROL, FILE_DATA)
        tries = Tries()
        await self.open(watch)
        meter = Meter(self.name, self.expected[0])
        while len(self.data) < self.expected[0]:
            meter.show(len(self.data))
            try:
                char, value = await watch.next(STALL_S)
                if char == FILE_CONTROL:
                    check(value[1], self.name)
                    continue
                missing = struct.unpack_from("<I", value)[0] != len(self.data)
            except TimeoutError:
                missing = True
            if missing:
                tries.again(len(self.data), Refused("%s: the watch sends no more" % self.name))
                await self.open(watch)
            else:
                self.data += value[4:]
        meter.show(len(self.data))
        if zlib.crc32(self.data) != self.expected[1]:
            raise Refused("%s: changed while it was read" % self.name)


async def transfer(connector, moving, step):
    tries = Tries()
    found = False
    while True:
        try:
            async with connector() as watch:
                found = True
                return await step(watch)
        except (LinkLost, TimeoutError) as error:
            if not found:
                raise
            reason = str(error) or "connection lost"
            tries.again(moving.reached, LinkLost(reason))
            print("\n%s, trying again" % reason, file=sys.stderr)


async def push(connector, name, data, gzip=False, base=None):
    upload = Upload(name, data, gzip)
    if base is not None:
        upload.add_base(base)
    await transfer(connector, upload, upload.send)


async def pull(connector, name):
    download = Download(name)
    await transfer(connector, download, download.receive)
    return bytes(download.data)


def cached_path(crc):
    cache = os.environ.get("XDG_CACHE_HOME") or os.path.expanduser("~/.cache")
    return os.path.join(cache, "asteroid-embedded", "%08x.img" % crc)


def save_flashed(data):
    path = cached_path(zlib.crc32(data))
    directory = os.path.dirname(path)
    try:
        os.makedirs(directory, exist_ok=True)
        with open(path, "wb") as file:
            file.write(data)
        images = glob.glob(os.path.join(glob.escape(directory), "*.img"))
        total = 0
        for i, image in enumerate(sorted(images, key=os.path.getmtime, reverse=True)):
            total += os.path.getsize(image)
            if i >= CACHE_COUNT or total > CACHE_SIZE:
                os.remove(image)
    except OSError as error:
        print("could not cache the image: %s" % error, file=sys.stderr)


async def find_base(watch):
    """The image installed on the watch, empty if it is not in the cache."""
    await watch.subscribe(FILE_CONTROL)
    status, size, crc = await request(watch, BASE, timeout=IMAGE_S)
    if status:
        print("no delta: the watch does not tell which image it has", file=sys.stderr)
        return b""
    try:
        base = read(cached_path(crc))
    except OSError:
        base = b""
    if len(base) != size or zlib.crc32(base) != crc:
        print("no delta: the image on the watch is not in the cache", file=sys.stderr)
        return b""
    return base


async def update(connector, data, base=None, ram=False):
    upload = Upload(BOOT_IMAGE, data, gzip=True)
    if base is not None:
        upload.add_base(base)

    async def send(watch):
        nonlocal base
        if base is None:
            base = await find_base(watch)
            if base:
                upload.add_base(base)
        await upload.send(watch)
        text = await execute(watch, "update check", write_out)
        number = re.search(r"update flash ([0-9a-f]{8})", text)
        if not number or int(number[1], 16) != zlib.crc32(data):
            raise Refused("the image was not %s" % ("started" if ram else "flashed"))
        if not ram:
            return await execute(watch, "update flash %s" % number[1], write_out)
        try:
            return await execute(watch, "update ramboot %s" % number[1], write_out)
        except LinkLost as error:
            # It may have started, trying again would send it once more.
            raise Refused("connection lost while starting the image") from error

    text = await transfer(connector, upload, send)
    if ram:
        if "starting the image" not in text:
            raise Refused("the image was not started")
        return
    if "written and read back" not in text and "holds this image already" not in text:
        raise Refused("the update failed")
    save_flashed(data)


def parse(args=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--name", help="codename of the watch")
    parser.add_argument(
        "--timeout",
        type=float,
        default=SCAN_S,
        metavar="SECONDS",
        help="how long to search (default: %(default)s)",
    )
    parser.add_argument("--soc", default="qcom", help="the build to symbolize addresses with")
    commands = parser.add_subparsers(dest="action", required=True)
    commands.add_parser("shell", help="the console, ctrl-D to leave")
    command = commands.add_parser("exec", help="run one console command")
    command.add_argument("command", nargs=argparse.REMAINDER)
    command = commands.add_parser("log", help="the last lines of the log")
    command.add_argument("lines", type=int, nargs="?", default=300)
    commands.add_parser("crash", help="the saved crashes")
    command = commands.add_parser("shot", help="save a screenshot")
    command.add_argument("local", nargs="?", default="screen.jpg")
    command = commands.add_parser("push", help="send a file")
    command.add_argument("--gzip", action="store_true", help="compress it on the way")
    command.add_argument("--base", metavar="IMAGE", help=BASE_HELP)
    command.add_argument("local")
    command.add_argument("remote")
    command = commands.add_parser("pull", help="receive a file")
    command.add_argument("remote")
    command.add_argument("local", nargs="?", help="the same name in this directory if left out")
    command = commands.add_parser("update", help="send a boot image and flash it")
    command.add_argument(
        "--base",
        metavar="IMAGE",
        help=BASE_HELP
        + "; if left out, the image on the watch is looked up in this computer's cache",
    )
    command.add_argument("--ram", action="store_true", help="start it from RAM without flashing it")
    command.add_argument("image")
    return parser.parse_args(args)


def read(path):
    with open(path, "rb") as file:
        return file.read()


def save(path, data):
    with open(path, "wb") as file:
        file.write(data)
    print("%s: %d bytes" % (path, len(data)))


async def perform(args, connector):
    run.ELF = os.path.join(run.ROOT, args.soc, "asteroid.elf")
    if args.action == "push":
        base = read(args.base) if args.base else None
        await push(connector, args.remote, read(args.local), args.gzip or bool(base), base)
    elif args.action == "pull":
        data = await pull(connector, args.remote)
        save(args.local or os.path.basename(args.remote), data)
    elif args.action == "update":
        base = read(args.base) if args.base else None
        await update(connector, read(args.image), base, args.ram)
    else:
        async with connector() as watch:
            if args.action == "shell":
                await shell(watch)
            elif args.action == "exec":
                await execute(watch, " ".join(args.command), write_out)
            elif args.action == "log":
                await show_log(watch, args.lines)
            elif args.action == "crash":
                await show_crash(watch)
            else:
                save(args.local, await screenshot(watch))


def main():
    args = parse()
    try:
        asyncio.run(perform(args, lambda: connect(args.name, args.timeout)))
    except KeyboardInterrupt:
        sys.exit(130)
    except (LinkLost, Refused, OSError) as error:
        sys.exit(str(error) or "connection lost")


if __name__ == "__main__":
    main()
