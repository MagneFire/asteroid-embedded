#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.11"
# dependencies = ["bsdiff4==1.4.4"]
# ///
"""tools/ble.py with a fake watch in place of bleak's client."""

import asyncio, contextlib, io, os, random, struct, sys, tempfile, types, zlib
from unittest import mock

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "tools"))
import ble  # noqa: E402

WINDOW = 8192


class LinkError(Exception):
    pass


def apply_delta(base, packed):
    delta, data, offset, position = zlib.decompress(packed, -15), b"", 0, 0
    while offset < len(delta):
        add_len, copy_len, seek = struct.unpack_from("<IIi", delta, offset)
        offset += 12
        old = base[position : position + add_len]
        assert len(old) == add_len
        added = delta[offset : offset + add_len]
        data += bytes((first + second) & 255 for first, second in zip(old, added, strict=True))
        offset += add_len
        data += delta[offset : offset + copy_len]
        offset += copy_len
        position += add_len + seek
        assert 0 <= position <= len(base)
    assert offset == len(delta)
    return data


class Peripheral:
    """CoreBluetooth's view of how much may be written, which macOS alone asks."""

    def __init__(self):
        self.asked = 0
        # The numbers of the writes it is not ready for, however long it is asked.
        self.stuck = ()
        self.writes = 0

    def service(self):
        return self

    def peripheral(self):
        return self

    def canSendWriteWithoutResponse(self):
        self.asked += 1
        if self.writes + 1 in self.stuck:
            return False
        return self.asked % 100 != 0


class Char:
    def __init__(self, uuid, size, peripheral):
        self.uuid, self.max_write_without_response_size = uuid, size
        self.obj = peripheral


class FakeWatch:
    def __init__(self, room=1 << 24, value_size=244):
        self.room, self.value_size = room, value_size
        self.files, self.upload = {}, None
        self.commands = {}
        self.missing = set()
        self.installed = b""
        self.refuse = {}
        self.requests = []
        # The numbers of the pieces that get lost, and of those that end the connection.
        self.lose, self.drop = set(), set()
        self.lose_reply = set()
        self.lose_command = set()
        self.lose_progress = False
        self.pieces = self.bytes = self.connections = 0
        self.typed = b""
        self.refuse_input = 0
        self.shot = b""
        self.peripheral = Peripheral()

    @contextlib.asynccontextmanager
    async def connect(self):
        self.connections += 1
        self.callbacks, self.is_connected = {}, True
        self.gap_sent = False
        self.services = self
        self.watch = ble.Watch(self, (LinkError,))
        try:
            yield self.watch
        finally:
            self.is_connected = False

    def disconnect(self):
        self.is_connected = False
        self.watch.disconnected()
        raise LinkError("gone")

    def get_characteristic(self, uuid):
        if uuid not in self.missing:
            return Char(uuid, self.value_size, self.peripheral)

    async def start_notify(self, char, callback):
        if char.uuid in self.callbacks:
            raise ValueError("Characteristic notifications already started")
        self.callbacks[char.uuid] = callback

    def notify(self, uuid, data):
        self.callbacks[uuid](None, bytearray(data))

    async def write_gatt_char(self, char, data, response):
        if not self.is_connected:
            raise LinkError("not connected")
        await asyncio.sleep(0)
        assert len(data) <= self.value_size
        if char.uuid == ble.FILE_DATA:
            assert not response
            self.peripheral.writes += 1
            self.piece(data)
            return
        assert response
        if char.uuid == ble.FILE_CONTROL:
            self.control(data[0], data[1:])
        elif char.uuid == ble.CONSOLE_EXEC:
            output, result = self.commands[data.decode()]
            if data.decode() in self.lose_command:
                self.lose_command.remove(data.decode())
                self.disconnect()
            for start in range(0, len(output), 20):
                self.notify(ble.CONSOLE_OUTPUT, output[start : start + 20])
            self.notify(ble.CONSOLE_EXEC, [result])
        elif char.uuid == ble.CONSOLE_INPUT:
            if self.refuse_input:
                self.refuse_input -= 1
                raise LinkError("insufficient resources")
            self.typed += data
        elif char.uuid == ble.SHOT_REQUEST:
            if not self.shot:
                self.notify(ble.SHOT_DATA, b"0")
                return
            self.notify(ble.SHOT_DATA, struct.pack("<I", len(self.shot)))
            for start in range(0, len(self.shot), 253):
                self.notify(ble.SHOT_DATA, self.shot[start : start + 253])

    def reply(self, code, status=0, value=0, extra=0):
        if code == ble.PROGRESS and self.lose_progress:
            return
        self.notify(ble.FILE_CONTROL, struct.pack("<BBII", code, status, value, extra))

    def control(self, code, data):
        if code in self.lose_reply:
            self.lose_reply.remove(code)
            self.handle(code, data, lambda *_: None)
            self.disconnect()
        self.handle(code, data, self.reply)

    def handle(self, code, data, reply):
        self.requests.append(code)
        if code in self.refuse:
            self.upload = None
            reply(code, self.refuse[code])
        elif code in (ble.OPEN, ble.OPEN_GZIP, ble.OPEN_DELTA):
            count = {ble.OPEN: 2, ble.OPEN_GZIP: 3, ble.OPEN_DELTA: 5}[code]
            size, crc, *values = struct.unpack_from("<%dI" % count, data)
            length, *base = values or [size]
            name = data[4 * count :].decode()
            if size + (length if values else 0) > self.room:
                reply(code, ble.E_SIZE)
                return
            if base and base != [len(self.installed), zlib.crc32(self.installed)]:
                reply(code, ble.E_BASE)
                return
            key = (name, size, crc, length, code)
            if not self.upload or self.upload[0] != key:
                self.upload = (key, bytearray())
                self.files.pop(name, None)
            self.gap_sent = False
            reply(code, 0, len(self.upload[1]), WINDOW)
        elif code == ble.BASE:
            if self.installed:
                reply(code, 0, len(self.installed), zlib.crc32(self.installed))
            else:
                reply(code, ble.E_BASE)
        elif code == ble.FINISH:
            (name, size, crc, length, opened), body = self.upload
            assert len(body) == length
            self.upload = None
            if opened == ble.OPEN_DELTA:
                body = apply_delta(self.installed, bytes(body))
            elif opened == ble.OPEN_GZIP:
                assert body[:4] == b"\x1f\x8b\x08\x00"
                body = zlib.decompress(body, 31)
            assert len(body) == size
            if zlib.crc32(body) != crc:
                reply(code, ble.E_CHECKSUM)
                return
            self.files[name] = bytes(body)
            reply(code, 0, size)
        elif code == ble.READ:
            offset, name = struct.unpack_from("<I", data)[0], data[4:].decode()
            file = self.files.get(name)
            if file is None:
                reply(code, ble.E_NOT_FOUND)
            elif offset > len(file):
                reply(code, ble.E_REQUEST)
            else:
                reply(code, 0, len(file), zlib.crc32(file))
                self.send(file, offset)

    def send(self, file, offset):
        for start in range(offset, len(file), 240):
            self.pieces += 1
            if self.pieces in self.drop:
                self.disconnect()
            if self.pieces not in self.lose:
                self.notify(ble.FILE_DATA, struct.pack("<I", start) + file[start : start + 240])

    def piece(self, data):
        self.pieces += 1
        self.bytes += len(data) - 4
        if self.pieces in self.drop:
            self.disconnect()
        if self.pieces in self.lose:
            return
        key, body = self.upload
        offset, before = struct.unpack_from("<I", data)[0], len(body)
        assert offset + len(data) - 4 <= before + WINDOW
        if offset != before:
            if offset > before and not self.gap_sent:
                self.gap_sent = True
                self.reply(ble.PROGRESS, ble.E_GAP, before)
            return
        self.gap_sent = False
        body += data[4:]
        if len(body) // 2048 != before // 2048 or len(body) == key[3]:
            self.reply(ble.PROGRESS, 0, len(body))


def noise(size):
    return random.Random(size).randbytes(size)


def refused(coroutine, error=ble.Refused):
    try:
        asyncio.run(coroutine)
    except error as caught:
        return str(caught)
    raise AssertionError("not refused")


async def on(watch, step, *args):
    async with watch.connect() as link:
        return await step(link, *args)


def test_console():
    watch = FakeWatch()
    long_text = b"line\n" * 1000
    watch.commands = {"help": (long_text, 0), "log 3": (b"busy", 1), "echo": (b"", 0)}
    seen = []
    assert asyncio.run(on(watch, ble.execute, "help", seen.append)) == long_text.decode()
    assert b"".join(seen) == long_text
    assert asyncio.run(on(watch, ble.execute, "echo")) == ""
    assert "another command" in refused(on(watch, ble.execute, "log 3"))
    assert "127" in refused(on(watch, ble.execute, "x" * 128))
    assert "127" in refused(on(watch, ble.execute, ""))

    watch.refuse_input = 2
    asyncio.run(on(watch, ble.type_text, b"a" * 500))
    assert watch.typed == b"a" * 500
    watch.missing.add(ble.CONSOLE_EXEC)
    assert "does not support" in refused(on(watch, ble.execute, "help"))

    async def cut(link):
        await link.subscribe(ble.CONSOLE_OUTPUT)
        link.disconnected()
        await link.next()

    refused(on(watch, cut), ble.LinkLost)


def test_symbols():
    watch = FakeWatch()
    record = "fault pc=00008000 lr=00008004\nstack: 00008008"
    text = "a\nprevious boot ended with:\n%s\n\nb\n" % record
    watch.commands = {"log 20": (text.encode(), 0), "crash": (record.encode(), 0)}
    found, before = [], ble.run.symbolize
    ble.run.symbolize = found.append
    ble.write_out = lambda data: None
    try:
        asyncio.run(on(watch, ble.show_log, 20))
        asyncio.run(on(watch, ble.show_crash))
    finally:
        ble.run.symbolize = before
    assert found == [record, record]


def test_shot():
    watch = FakeWatch()
    assert "no screenshot" in refused(on(watch, ble.screenshot))
    watch.shot = noise(10000)
    assert asyncio.run(on(watch, ble.screenshot)) == watch.shot


def test_push():
    data = noise(100000)
    for size in (0, 1, 239, 240, 2048, 100000):
        for value_size in (20, 182, 244, 512):
            watch = FakeWatch(value_size=value_size)
            asyncio.run(ble.push(watch.connect, "/f", data[:size]))
            assert watch.files == {"/f": data[:size]}
            assert watch.bytes == size and watch.connections == 1
    if sys.platform == "darwin":
        assert watch.peripheral.asked > watch.pieces

    asyncio.run(ble.push(watch.connect, "/f", data))
    assert watch.bytes == len(data) and watch.connections == 2


def test_push_losses():
    data = noise(100000)
    ble.STALL_S = 0.05
    count = -(-len(data) // 240)
    for lose in ({1}, {count}, {50, 51, 90}, set(range(100, 135)), {count - 1, count, count + 1}):
        watch = FakeWatch()
        watch.lose = lose
        asyncio.run(ble.push(watch.connect, "/f", data))
        assert watch.files["/f"] == data and watch.connections == 1, lose
        assert watch.bytes < len(data) + len(lose) * WINDOW

    watch = FakeWatch()
    watch.lose = range(100, 1 << 30)
    assert "takes no more" in refused(ble.push(watch.connect, "/f", data))


@mock.patch.object(sys, "platform", "darwin")
@mock.patch.object(ble, "WRITE_READY_S", 0.001)
@mock.patch.object(ble, "STALL_S", 0.05)
def test_push_stuck():
    def push(watch):
        return asyncio.wait_for(ble.push(watch.connect, "/f", data), 20)

    data = noise(100000)
    for stuck in ({1}, {50, 200}, range(1, 1 << 30)):
        watch = FakeWatch()
        watch.peripheral.stuck = stuck
        asyncio.run(push(watch))
        assert watch.files["/f"] == data and watch.connections == 1, stuck
        assert watch.bytes == len(data)

    watch = FakeWatch()
    watch.lose_progress = True
    asyncio.run(push(watch))
    assert watch.files["/f"] == data and watch.connections == 1

    watch = FakeWatch()
    watch.peripheral.stuck = watch.lose = range(100, 1 << 30)
    assert "takes no more" in refused(push(watch))


def test_push_resume():
    data = noise(100000)
    watch = FakeWatch()
    watch.drop = {100, 200, 201, 300}
    asyncio.run(ble.push(watch.connect, "/f", data))
    assert watch.files["/f"] == data and watch.connections == 5
    assert watch.bytes < len(data) + 4 * WINDOW

    watch = FakeWatch()
    watch.lose_reply = {ble.FINISH}
    asyncio.run(ble.push(watch.connect, "/f", data))
    assert watch.files["/f"] == data and watch.connections == 2
    assert watch.bytes == len(data)

    watch = FakeWatch()
    watch.drop = range(100, 1 << 30)
    refused(ble.push(watch.connect, "/f", data), ble.LinkLost)
    assert watch.connections <= ble.TRIES + 2

    @contextlib.asynccontextmanager
    async def nowhere():
        tries.append(1)
        raise ble.LinkLost("not found")
        yield

    tries = []
    assert refused(ble.push(nowhere, "/f", data), ble.LinkLost) == "not found"
    assert len(tries) == 1


def test_gzip():
    data = noise(1000) * 50
    watch = FakeWatch()
    watch.drop = {3}
    asyncio.run(ble.push(watch.connect, "/f", data, gzip=True))
    assert watch.files["/f"] == data and watch.bytes < 10000

    for watch, sent in ((FakeWatch(room=50000), data), (FakeWatch(), noise(5000))):
        asyncio.run(ble.push(watch.connect, "/f", sent, gzip=True))
        assert watch.files["/f"] == sent and watch.bytes == len(sent)
    assert "too large" in refused(ble.push(FakeWatch(room=100).connect, "/f", data, gzip=True))


def rebuilt(base):
    data = bytearray(base)
    for offset in range(100, len(data), 997):
        data[offset] = (data[offset] + 4) & 255
    return bytes(data[40000:50000] + data[:20000] + noise(300) + data[21000:40000] + data[50000:])


def test_make_delta():
    base = noise(100000)
    data = rebuilt(base)
    delta = ble.make_delta(base, data)
    assert apply_delta(base, delta) == data and len(delta) < 2500
    for old, new in ((b"", data), (base, b""), (base, base), (b"", b""), (base, noise(500))):
        assert apply_delta(old, ble.make_delta(old, new)) == new


def test_delta():
    base = noise(100000)
    data = rebuilt(base)
    watch = FakeWatch()
    watch.installed = base
    watch.drop = {3}
    asyncio.run(ble.push(watch.connect, "/f", data, gzip=True, base=base))
    assert watch.files["/f"] == data and watch.bytes < 2500 and watch.connections == 2
    assert ble.OPEN_GZIP not in watch.requests

    watch = FakeWatch()
    watch.installed = base
    asyncio.run(ble.push(watch.connect, "/f", noise(5000), gzip=True, base=base))
    assert watch.files["/f"] == noise(5000) and ble.OPEN_DELTA not in watch.requests


def test_delta_refused():
    base = noise(1000) * 100
    data = rebuilt(base)
    packed = len(ble.deflate(data, 31))
    for status in (ble.E_REQUEST, ble.E_SIZE, ble.E_BASE):
        watch = FakeWatch()
        watch.refuse = {ble.OPEN_DELTA: status}
        asyncio.run(ble.push(watch.connect, "/f", data, gzip=True, base=base))
        assert watch.files["/f"] == data and watch.bytes == packed and watch.connections == 1
        assert watch.requests.count(ble.OPEN_DELTA) == watch.requests.count(ble.OPEN_GZIP) == 1

    for room, opened in ((1 << 24, ble.OPEN_GZIP), (len(data), ble.OPEN)):
        watch = FakeWatch(room=room)
        watch.installed = data
        asyncio.run(ble.push(watch.connect, "/f", data, gzip=True, base=base))
        assert watch.files["/f"] == data and watch.requests[-2:] == [opened, ble.FINISH]

    for status in (ble.E_DELTA, ble.E_CHECKSUM):
        watch = FakeWatch()
        watch.installed = base
        handle = watch.handle

        def refuse_first(code, content, reply, watch=watch, handle=handle, status=status):
            watch.refuse = {}
            if code == ble.FINISH and watch.upload[0][4] == ble.OPEN_DELTA:
                watch.refuse = {code: status}
            handle(code, content, reply)

        watch.handle = refuse_first
        asyncio.run(ble.push(watch.connect, "/f", data, gzip=True, base=base))
        assert watch.files["/f"] == data and watch.requests.count(ble.FINISH) == 2
        assert watch.connections == 1


def test_pull():
    data = noise(100000)
    ble.STALL_S = 0.05
    for size in (0, 1, 240, 100000):
        watch = FakeWatch()
        watch.files["screen.jpg"] = data[:size]
        assert asyncio.run(ble.pull(watch.connect, "screen.jpg")) == data[:size]
    count = watch.pieces
    for lose, drop, connections in (({7}, {}, 1), ({count}, {}, 1), ({5}, {100, 300}, 3)):
        watch = FakeWatch()
        watch.files["/f"] = data
        watch.lose, watch.drop = lose, drop
        assert asyncio.run(ble.pull(watch.connect, "/f")) == data
        assert watch.connections == connections
    assert "no such file" in refused(ble.pull(watch.connect, "/none"))

    watch = FakeWatch()
    watch.files["/f"] = data
    watch.drop = {100}
    connect = watch.connect

    @contextlib.asynccontextmanager
    async def replaced():
        if watch.connections:
            watch.files["/f"] = data[:30000]
        async with connect() as link:
            yield link

    assert asyncio.run(ble.pull(replaced, "/f")) == data[:30000]


def test_update():
    data = noise(1000) * 20
    number = "%08x" % zlib.crc32(data)
    flash = "update flash " + number
    fits = b"update: 20000 bytes fit boot, for swift: update flash %s\n" % number.encode()
    for checked, flashed, fine in (
        (fits, b"update: written and read back, reboot to start it\n", True),
        (fits, b"update: boot holds this image already\n", True),
        (fits, b"update: FAILED: neither\n", False),
        (b"update: refused: no device tree for this watch\n", None, False),
        (b"update: fits: update flash 00000000\n", None, False),
    ):
        watch = FakeWatch()
        watch.commands = {"update check": (checked, 0)}
        if flashed:
            watch.commands[flash] = (flashed, 0)
        if fine:
            asyncio.run(ble.update(watch.connect, data))
        else:
            refused(ble.update(watch.connect, data))
        assert watch.files["/boot.img"] == data and watch.bytes < len(data)


def test_update_delta():
    first = noise(50000)
    second, third = rebuilt(first * 2), first * 2

    def flash(watch, data, base=None):
        done = b"update: written and read back, reboot to start it\n" if works else b"FAILED\n"
        command = "update flash %08x" % zlib.crc32(data)
        watch.commands = {"update check": (command.encode(), 0), command: (done, 0)}
        watch.files, watch.bytes, watch.requests = {}, 0, []
        if not works:
            refused(ble.update(watch.connect, data, base))
            return None
        asyncio.run(ble.update(watch.connect, data, base))
        assert watch.files["/boot.img"] == data
        watch.installed = data
        assert ble.read(ble.cached_path(zlib.crc32(data))) == data
        assert (ble.BASE in watch.requests) == (base is None)
        return ble.OPEN_DELTA in watch.requests, watch.bytes < 5000

    with tempfile.TemporaryDirectory() as cache:
        with mock.patch.dict(os.environ, XDG_CACHE_HOME=cache):
            assert ble.cached_path(0xABC) == os.path.join(cache, "asteroid-embedded/00000abc.img")
            works, watch = True, FakeWatch()
            assert flash(watch, third) == (False, False)
            assert flash(watch, second) == (True, True)
            assert flash(watch, third) == (True, True)
            works = False
            flash(watch, second)
            works = True
            assert flash(watch, third + b"more") == (True, True)

            other = FakeWatch()
            other.installed = second
            assert flash(other, third) == (True, True)
            other.lose_reply = {ble.BASE}
            assert flash(other, second) == (True, True)

            watch.installed = first
            assert flash(watch, third) == (False, False)
            watch.installed = first
            assert flash(watch, first + b"new", first) == (True, True)
            for status in (ble.E_REQUEST, ble.E_BASE):
                watch.refuse = {ble.BASE: status}
                assert flash(watch, third) == (False, False)
            watch.refuse = {}
            for damaged in (third[:-1], b"x" + third[1:]):
                watch.installed = third
                with open(ble.cached_path(zlib.crc32(third)), "wb") as file:
                    file.write(damaged)
                assert flash(watch, second) == (False, False)


def test_update_ram():
    installed = noise(50000)
    data = rebuilt(installed)
    number = "%08x" % zlib.crc32(data)
    fits = b"update: 50000 bytes fit boot, for minnow: update flash %s\n" % number.encode()
    unsupported = b"update: refused: this SoC cannot start an image from RAM\n"

    with tempfile.TemporaryDirectory() as cache:
        with mock.patch.dict(os.environ, XDG_CACHE_HOME=cache):
            for cached, checked, started, fine in (
                (False, fits, b"update: starting the image from RAM\n", True),
                (True, fits, b"update: starting the image from RAM\n", True),
                (True, fits, unsupported, False),
                (True, b"update: refused: checksum does not match\n", None, False),
                (True, fits.replace(number.encode(), b"00000000"), None, False),
            ):
                if cached:
                    ble.save_flashed(installed)
                watch = FakeWatch()
                watch.installed = installed
                watch.commands = {"update check": (checked, 0)}
                if started:
                    watch.commands["update ramboot " + number] = (started, 0)
                if fine:
                    asyncio.run(ble.update(watch.connect, data, ram=True))
                else:
                    error = refused(ble.update(watch.connect, data, ram=True))
                    assert "not started" in error
                assert watch.files["/boot.img"] == data
                assert (ble.OPEN_DELTA in watch.requests) == cached
                assert not os.path.exists(ble.cached_path(zlib.crc32(data)))
                if cached:
                    assert ble.read(ble.cached_path(zlib.crc32(installed))) == installed


def test_update_lost():
    data = noise(20000)
    number = "%08x" % zlib.crc32(data)
    for ram, command, done in (
        (False, "update flash ", b"update: boot holds this image already\n"),
        (True, "update ramboot ", b"update: starting the image from RAM\n"),
    ):
        watch = FakeWatch()
        watch.commands = {
            "update check": (b"update flash " + number.encode(), 0),
            command + number: (done, 0),
        }
        watch.lose_command = {command + number}
        with tempfile.TemporaryDirectory() as cache:
            with mock.patch.dict(os.environ, XDG_CACHE_HOME=cache):
                update = ble.update(watch.connect, data, ram=ram)
                if ram:
                    assert "connection lost" in refused(update)
                else:
                    asyncio.run(update)
        assert watch.connections == (1 if ram else 2)
        assert watch.requests.count(ble.FINISH) == 1


def test_cache_errors():
    base = noise(50000)
    data = rebuilt(base)
    command = "update flash %08x" % zlib.crc32(data)
    done = b"update: written and read back, reboot to start it\n"

    def flash():
        watch = FakeWatch()
        watch.installed = base
        watch.commands = {"update check": (command.encode(), 0), command: (done, 0)}
        errors = io.StringIO()
        with contextlib.redirect_stderr(errors):
            asyncio.run(ble.update(watch.connect, data))
        assert watch.files["/boot.img"] == data and watch.connections == 1
        return ble.OPEN_DELTA in watch.requests, errors.getvalue()

    with tempfile.TemporaryDirectory() as directory:
        blocked = os.path.join(directory, "file")
        open(blocked, "wb").close()
        with mock.patch.dict(os.environ, XDG_CACHE_HOME=blocked):
            delta, errors = flash()
            assert not delta and "could not cache the image" in errors

        with mock.patch.dict(os.environ, XDG_CACHE_HOME=directory):
            ble.save_flashed(base)
            with mock.patch.object(ble, "read", side_effect=PermissionError):
                delta, errors = flash()
                assert not delta and "not in the cache" in errors
            for name in ("getmtime", "getsize"):
                with mock.patch.object(os.path, name, side_effect=FileNotFoundError):
                    delta, errors = flash()
                    assert delta and "could not cache the image" in errors


def test_cache_limits():
    def names():
        return set(os.listdir(os.path.join(cache, "asteroid-embedded")))

    def save(number, size=100):
        data = bytes([number]) * size
        ble.save_flashed(data)
        path = ble.cached_path(zlib.crc32(data))
        os.utime(path, (number, number))
        return os.path.basename(path)

    with tempfile.TemporaryDirectory() as cache:
        with mock.patch.dict(os.environ, XDG_CACHE_HOME=cache):
            saved = [save(number) for number in range(ble.CACHE_COUNT + 3)]
            assert names() == set(saved[3:])
            save(4)
            assert names() == set(saved[3:])
            with mock.patch.object(ble, "CACHE_SIZE", 1000):
                large = save(100, 750)
                assert names() == {large, *saved[-2:]}
                largest = save(101, 1000)
                assert names() == {largest}


def test_connect():
    found = [("swift", [ble.ADVERTISED]), ("other", []), ("minnow", [ble.ADVERTISED])]
    clients, timeouts = [], []

    class Scanner:
        async def find_device_by_filter(matches, timeout):
            timeouts.append(timeout)
            for name, uuids in found:
                advert = types.SimpleNamespace(local_name=name, service_uuids=uuids)
                if matches(types.SimpleNamespace(name=None), advert):
                    return types.SimpleNamespace(name=name)

    class Client:
        def __init__(self, device, disconnected_callback, services):
            assert ble.CONSOLE_SERVICE in services and ble.FILE_SERVICE in services
            self.device, self.gone = device, disconnected_callback
            self.is_connected = False
            clients.append(self)

        async def connect(self):
            if self.device.name == "minnow":
                raise LinkError("out of range")
            self.is_connected = True

        async def disconnect(self):
            self.is_connected = False
            self.gone(self)

    async def use(name, *timeout):
        async with ble.connect(name, *timeout) as watch:
            assert watch.client.is_connected and not watch.lost
            watch.client.gone(watch.client)
            await watch.next()

    modules = {
        "bleak": types.SimpleNamespace(BleakClient=Client, BleakScanner=Scanner),
        "bleak.exc": types.SimpleNamespace(BleakError=LinkError),
    }
    before = {name: sys.modules.get(name) for name in modules}
    sys.modules.update(modules)
    try:
        for name in (None, "swift"):
            refused(use(name), ble.LinkLost)
            assert clients[-1].device.name == "swift" and not clients[-1].is_connected
        assert "out of range" in refused(use("minnow"), ble.LinkLost)
        assert timeouts == [ble.SCAN_S] * 3
        error = refused(use("ray", 5), ble.LinkLost)
        assert timeouts[-1] == 5 and "ray not found in 5 s" in error
        assert "wake it" in error and "phone" in error and "--timeout" in error
    finally:
        for name, module in before.items():
            if module:
                sys.modules[name] = module
            else:
                del sys.modules[name]


def test_arguments():
    args = ble.parse(["--name", "swift", "exec", "log", "3"])
    assert args.name == "swift" and args.command == ["log", "3"]
    assert ble.parse(["push", "--gzip", "a", "/b"]).gzip
    assert ble.parse(["push", "--base", "old", "a", "/b"]).base == "old"
    args = ble.parse(["update", "a"])
    assert args.base is None and not args.ram
    assert ble.parse(["update", "--ram", "a"]).ram
    args = ble.parse(["log"])
    assert args.lines == 300 and args.timeout == ble.SCAN_S
    assert ble.parse(["--timeout", "60", "log"]).timeout == 60


def main():
    cache = tempfile.TemporaryDirectory()
    environment = mock.patch.dict(os.environ, XDG_CACHE_HOME=cache.name)
    with cache, environment, contextlib.redirect_stderr(io.StringIO()):
        test_console()
        test_symbols()
        test_shot()
        test_push()
        test_push_losses()
        test_push_stuck()
        test_push_resume()
        test_gzip()
        test_make_delta()
        test_delta()
        test_delta_refused()
        test_pull()
        test_update()
        test_update_delta()
        test_update_ram()
        test_update_lost()
        test_cache_errors()
        test_cache_limits()
        test_connect()
        test_arguments()
    print("ble_test: ok")


if __name__ == "__main__":
    main()
