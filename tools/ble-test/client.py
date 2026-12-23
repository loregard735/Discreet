#!/usr/bin/env python3
import argparse
import asyncio
import struct
import sys
import time

SERVICE = "d15c0001-7e57-4b1d-9a3c-5e2f8a6b4c01"
REQUEST = "d15c0002-7e57-4b1d-9a3c-5e2f8a6b4c01"
RESPONSE = "d15c0003-7e57-4b1d-9a3c-5e2f8a6b4c01"
LIVE = "d15c0004-7e57-4b1d-9a3c-5e2f8a6b4c01"

MAX_REQUEST = 49152
HEADER_LEN = 4
LAST_BIT = 0x8000
LIVE_LEN = 24
TEMP_INVALID = -32768

FLAGS = ["extracting", "pumpRunning", "steam", "manual", "scaleWeightValid",
         "profileActive", "replayArmed", "wifiConnected"]


def encode_request(req_id, method, path, body=b"", payload=240):
    data = f"{method} {path}\n".encode() + body
    if len(data) > MAX_REQUEST:
        raise ValueError(f"request is {len(data)} bytes, limit is {MAX_REQUEST}")
    payload = max(1, payload)
    frames = []
    pieces = [data[i:i + payload] for i in range(0, len(data), payload)] or [b""]
    for i, piece in enumerate(pieces):
        seq = i | (LAST_BIT if i == len(pieces) - 1 else 0)
        frames.append(struct.pack("<HH", req_id, seq) + piece)
    return frames


def decode_frame(frame):
    if len(frame) < HEADER_LEN:
        raise ValueError("frame shorter than header")
    req_id, seq = struct.unpack_from("<HH", frame)
    return req_id, seq & 0x7FFF, bool(seq & LAST_BIT), frame[HEADER_LEN:]


def parse_response(data):
    end = data.find(b"\n\n")
    if end < 0:
        raise ValueError("response has no blank line after head")
    lines = data[:end].decode("utf-8", "replace").split("\n")
    status, _, ctype = lines[0].partition(" ")
    headers = []
    for line in lines[1:]:
        name, _, value = line.partition(": ")
        headers.append((name, value))
    return int(status), ctype, headers, data[end + 2:]


def decode_live(data):
    if len(data) < LIVE_LEN:
        raise ValueError(f"live packet is {len(data)} bytes, expected {LIVE_LEN}")
    (ver, flags, counter, temp, target_temp, pressure, target_pressure, weight,
     ext_ms, phase, pump, manual, battery, wifi_left) = struct.unpack_from("<BBHhhHHhIbBBBH", data)
    return {
        "version": ver,
        "flags": [n for i, n in enumerate(FLAGS) if flags & (1 << i)],
        "changeCounter": counter,
        "tempC": None if temp == TEMP_INVALID else temp / 10,
        "targetTempC": None if target_temp == TEMP_INVALID else target_temp / 10,
        "pressureBar": pressure / 100,
        "targetPressureBar": None if target_pressure == 0xFFFF else target_pressure / 100,
        "weightG": weight / 10,
        "extractionMs": ext_ms,
        "phase": None if phase == -1 else phase,
        "pumpPower": pump,
        "manualBar": manual / 10,
        "scaleBattery": None if battery == 255 else battery,
        "wifiOffInS": None if wifi_left == 0xFFFF else wifi_left,
    }


class LiveStats:
    def __init__(self):
        self.times = []

    def add(self, t):
        rate = 1 / (t - self.times[-1]) if self.times and t > self.times[-1] else None
        self.times.append(t)
        return rate

    def summary(self):
        n = len(self.times)
        if n < 2:
            return f"live: {n} packet(s)"
        span = self.times[-1] - self.times[0]
        gap = max(b - a for a, b in zip(self.times, self.times[1:]))
        return f"live: {n} packets in {span:.2f} s, {(n - 1) / span:.1f} Hz, longest gap {gap * 1000:.0f} ms"


class Assembler:
    def __init__(self):
        self.parts = {}
        self.next_index = {}

    def add(self, frame):
        req_id, index, last, payload = decode_frame(frame)
        if index != self.next_index.get(req_id, 0):
            raise ValueError(f"id {req_id}: frame {index} out of order")
        self.parts.setdefault(req_id, bytearray()).extend(payload)
        self.next_index[req_id] = index + 1
        if last:
            return req_id, bytes(self.parts.pop(req_id))
        return None


def selftest():
    frames = encode_request(7, "GET", "/getValues?x=1", b"", 240)
    assert frames == [bytes([7, 0, 0, 0x80]) + b"GET /getValues?x=1\n"], frames
    frames = encode_request(0x0102, "POST", "/a", b"x" * 10, 8)
    assert len(frames) == 3
    assert frames[0][:4] == bytes([2, 1, 0, 0]) and frames[2][:4] == bytes([2, 1, 2, 0x80])
    assert b"".join(f[4:] for f in frames) == b"POST /a\n" + b"x" * 10
    try:
        encode_request(1, "POST", "/a", b"x" * MAX_REQUEST)
        assert False
    except ValueError:
        pass

    text = b"200 text/plain\nX-Log-Size: 12\nX-Log-Name: a.csv\n\nhello body"
    asm = Assembler()
    done = None
    chunks = [text[i:i + 16] for i in range(0, len(text), 16)]
    for i, c in enumerate(chunks):
        seq = i | (LAST_BIT if i == len(chunks) - 1 else 0)
        done = asm.add(struct.pack("<HH", 9, seq) + c)
        assert (done is None) == (i < len(chunks) - 1)
    assert done[0] == 9
    status, ctype, headers, body = parse_response(done[1])
    assert (status, ctype, body) == (200, "text/plain", b"hello body")
    assert headers == [("X-Log-Size", "12"), ("X-Log-Name", "a.csv")]
    status, ctype, headers, body = parse_response(b"404 text/plain\n\nnot found")
    assert (status, headers, body) == (404, [], b"not found")
    try:
        asm.add(struct.pack("<HH", 10, 1) + b"x")
        assert False
    except ValueError:
        pass

    pkt = bytes([1, 0xD5, 0x34, 0x12, 0xA7, 0x03, 0xCE, 0xFF, 0x83, 0x03, 0x84, 0x03, 0x85, 0xFF,
                 0x04, 0x03, 0x02, 0x01, 3, 55, 65, 87, 0x57, 0x02])
    d = decode_live(pkt)
    assert d["flags"] == ["extracting", "steam", "scaleWeightValid", "replayArmed", "wifiConnected"]
    assert d["changeCounter"] == 0x1234 and d["tempC"] == 93.5 and d["targetTempC"] == -5.0
    assert d["pressureBar"] == 8.99 and d["targetPressureBar"] == 9.0 and d["weightG"] == -12.3
    assert d["extractionMs"] == 0x01020304 and d["phase"] == 3 and d["pumpPower"] == 55
    assert d["manualBar"] == 6.5 and d["scaleBattery"] == 87 and d["wifiOffInS"] == 599
    idle = bytes([1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF, 0, 0, 0, 0, 0, 0, 0xFF, 0, 0, 255, 0xFF, 0xFF])
    none = decode_live(idle)
    assert none["targetPressureBar"] is None and none["phase"] is None
    assert none["scaleBattery"] is None and none["wifiOffInS"] is None
    assert none["tempC"] == 0 and none["targetTempC"] == 0
    fault = bytearray(idle)
    fault[4:8] = bytes([0x00, 0x80, 0x00, 0x80])
    fault = decode_live(bytes(fault))
    assert fault["tempC"] is None and fault["targetTempC"] is None

    st = LiveStats()
    assert st.add(10.0) is None and st.add(10.2) == 1 / (10.2 - 10.0) and st.add(10.6) is not None
    assert st.summary().startswith("live: 3 packets in 0.60 s, 3.3 Hz, longest gap 400 ms"), st.summary()
    assert LiveStats().summary() == "live: 0 packet(s)"
    print("selftest ok")


def load_bleak():
    try:
        import bleak
    except ImportError:
        sys.exit("bleak is required: pip install bleak")
    return bleak


async def connect(bleak, address):
    if not address:
        print("scanning...", file=sys.stderr)
        dev = await bleak.BleakScanner.find_device_by_filter(
            lambda d, adv: SERVICE in [u.lower() for u in adv.service_uuids], timeout=15)
        if not dev:
            sys.exit("no Discreet found (is it inside the 10 minute window, or already paired?)")
        address = dev
    client = bleak.BleakClient(address)
    await client.connect()
    mtu = getattr(client, "mtu_size", None)
    print(f"mtu {mtu}", file=sys.stderr)
    return client, mtu


def current_mtu(client, fallback):
    return getattr(client, "mtu_size", None) or fallback


async def do_request(client, mtu, req_id, method, path, body, timeout):
    asm = Assembler()
    loop = asyncio.get_running_loop()
    result = loop.create_future()
    last = [time.monotonic()]

    def on_response(_, data):
        last[0] = time.monotonic()
        if result.done():
            return
        try:
            done = asm.add(bytes(data))
        except ValueError as e:
            result.set_exception(e)
            return
        if done and done[0] == req_id:
            result.set_result(done[1])

    await client.start_notify(RESPONSE, on_response)
    try:
        mtu = current_mtu(client, mtu)
        payload = max(20, (mtu or 23) - 3) - HEADER_LEN
        for frame in encode_request(req_id, method, path, body, payload):
            await client.write_gatt_char(REQUEST, frame, response=True)
        last[0] = time.monotonic()
        while not result.done():
            left = timeout - (time.monotonic() - last[0])
            if left <= 0:
                raise asyncio.TimeoutError(f"no response frame for {timeout} s")
            await asyncio.wait({result}, timeout=left)
        raw = result.result()
    finally:
        await client.stop_notify(RESPONSE)
    return parse_response(raw)


async def cmd_req(args, method, path, body_file):
    bleak = load_bleak()
    body = open(body_file, "rb").read() if body_file else b""
    client, mtu = await connect(bleak, args.address)
    stats = LiveStats() if getattr(args, "live", False) else None
    try:
        if stats:
            def on_live(_, data):
                rate = stats.add(time.monotonic())
                hz = f"{rate:5.1f} Hz" if rate else "    - Hz"
                print("live", hz, decode_live(bytes(data)), file=sys.stderr, flush=True)
            await client.start_notify(LIVE, on_live)
        status, ctype, headers, body = await do_request(client, mtu, 1, method, path, body, args.timeout)
    finally:
        if stats:
            print(stats.summary(), file=sys.stderr)
        await client.disconnect()
    print(f"status {status}\ntype {ctype}", file=sys.stderr)
    for n, v in headers:
        print(f"{n}: {v}", file=sys.stderr)
    if args.output:
        with open(args.output, "wb") as f:
            f.write(body)
        print(f"{len(body)} bytes -> {args.output}", file=sys.stderr)
    else:
        sys.stdout.buffer.write(body)
        sys.stdout.buffer.flush()
    return 0 if status < 400 else 1


async def cmd_live(args):
    bleak = load_bleak()
    client, _ = await connect(bleak, args.address)
    queue = asyncio.Queue()
    await client.start_notify(LIVE, lambda _, data: queue.put_nowait((time.monotonic(), bytes(data))))
    last = None
    n = 0
    try:
        while args.count is None or n < args.count:
            t, data = await asyncio.wait_for(queue.get(), args.timeout)
            rate = f"{1 / (t - last):5.1f} Hz" if last else "    - Hz"
            last = t
            n += 1
            print(time.strftime("%H:%M:%S"), rate, decode_live(data), flush=True)
    finally:
        await client.disconnect()


def main():
    p = argparse.ArgumentParser(description="Discreet Bluetooth test client")
    p.add_argument("--address", help="device address; skips scanning")
    p.add_argument("--timeout", type=float, default=10, help="seconds to wait for each response frame or packet")
    p.add_argument("-o", "--output", help="write the response body to this file")
    sub = p.add_subparsers(dest="cmd", required=True)
    r = sub.add_parser("req")
    r.add_argument("method")
    r.add_argument("path")
    r.add_argument("body_file", nargs="?")
    r.add_argument("--live", action="store_true", help="also subscribe to the live packet; print it to stderr")
    lv = sub.add_parser("live")
    lv.add_argument("--count", type=int)
    sub.add_parser("wifi")
    sub.add_parser("selftest")
    args = p.parse_args()
    if args.cmd == "selftest":
        selftest()
        return 0
    if args.cmd == "req":
        return asyncio.run(cmd_req(args, args.method.upper(), args.path, args.body_file))
    if args.cmd == "wifi":
        return asyncio.run(cmd_req(args, "GET", "/wifi?on=1", None))
    return asyncio.run(cmd_live(args)) or 0


if __name__ == "__main__":
    sys.exit(main())
