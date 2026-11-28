"""Measure MJPEG delivery and concurrent HTTP requests on a running camera."""

import argparse
import json
import math
import statistics
import sys
import time
import zlib
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass
from email.parser import BytesHeaderParser
from http.client import HTTPException
from urllib.error import HTTPError
from urllib.request import ProxyHandler, build_opener


def request(base, path):
    return build_opener(ProxyHandler({})).open(base + path, timeout=6)


def status(base):
    with request(base, "/status") as response:
        return json.load(response)


def jpeg_size(data):
    if not data.startswith(b"\xff\xd8") or not data.endswith(b"\xff\xd9"):
        raise ValueError("Incomplete JPEG")
    offset = 2
    while offset + 9 <= len(data) and data[offset] == 0xFF:
        marker = data[offset + 1]
        if marker == 0xFF:
            offset += 1
            continue
        size = int.from_bytes(data[offset + 2:offset + 4], "big")
        if marker in (0xC0, 0xC1, 0xC2):
            height = int.from_bytes(data[offset + 5:offset + 7], "big")
            width = int.from_bytes(data[offset + 7:offset + 9], "big")
            return width, height
        if size < 2 or marker == 0xDA:
            break
        offset += 2 + size
    raise ValueError("Missing JPEG image dimensions")


def read_part(response, compact=False, previous=b"", verify=False):
    boundary = response.readline(128)
    if boundary == b"\r\n":
        boundary += response.readline(128)
    if boundary not in (b"--frame\r\n", b"\r\n--frame\r\n"):
        raise ValueError(f"Stream ended or invalid frame boundary: {boundary!r}")
    headers = bytearray()
    while len(headers) < 1024:
        line = response.readline(256)
        if not line or not line.endswith(b"\r\n"):
            raise ValueError("Incomplete frame header")
        headers.extend(line)
        if line == b"\r\n":
            break
    else:
        raise ValueError("Frame header too long")
    fields = BytesHeaderParser().parsebytes(bytes(headers))
    length = int(fields.get("Content-Length", ""))
    prefix = int(fields.get("X-Jpeg-Prefix", "0")) if compact else 0
    mime = "application/octet-stream" if compact else "image/jpeg"
    if (fields.get_content_type() != mime or not 0 <= prefix <= min(len(previous), 1024)
            or not 0 < length <= 8 * 1024 * 1024 - prefix):
        raise ValueError("Invalid MJPEG part")
    data = response.read(length)
    if len(data) != length:
        raise ValueError("Incomplete MJPEG part")
    frame = previous[:prefix] + data if prefix else data
    if verify and zlib.crc32(frame) != int(fields.get("X-Jpeg-Crc32", ""), 16):
        raise ValueError("JPEG differs from camera checksum")
    part_bytes = len(boundary) + len(headers) + length
    plain_header = (f"Content-Type: image/jpeg\r\nContent-Length: {len(frame)}\r\n"
                    f"X-Timestamp: {fields.get('X-Timestamp', '')}\r\n\r\n").encode("ascii")
    return frame, prefix, part_bytes, len(boundary) + len(plain_header) + len(frame)


def read_frame(response):
    return read_part(response)[0]


def wait_idle(base):
    deadline = time.monotonic() + 8
    while time.monotonic() < deadline:
        try:
            current = status(base)
            if not current["stream_active"]:
                return current
        except (OSError, HTTPException):
            pass
        time.sleep(0.1)
    raise TimeoutError("Could not confirm an idle viewer slot within 8 s")


@dataclass
class Probe:
    status: dict | None = None
    status_ms: float | None = None
    capture_ms: float | None = None
    busy_ms: float | None = None
    error: str | None = None


def probe(base, capture_size, profile, check_busy):
    result = Probe()
    path = "/status"
    try:
        start = time.monotonic()
        result.status = status(base)
        result.status_ms = (time.monotonic() - start) * 1000
        if not result.status["stream_active"]:
            raise ValueError("Stream unexpectedly inactive")
        if result.status.get("stream_profile", profile) != profile:
            raise ValueError("Wrong active preview profile")

        path = "/capture"
        start = time.monotonic()
        with request(base, path) as response:
            if response.headers.get_content_type() != "image/jpeg" or jpeg_size(response.read()) != capture_size:
                raise ValueError("Invalid JPEG capture or resolution")
        result.capture_ms = (time.monotonic() - start) * 1000
        if check_busy:
            path = "second /stream"
            start = time.monotonic()
            try:
                other = "/stream/smooth" if profile == "detail" and "smooth" in result.status else "/stream"
                with request(base, other):
                    raise ValueError("Second viewer was admitted")
            except HTTPError as error:
                with error:
                    if error.code != 503:
                        raise
                    if int(error.headers.get("Retry-After", "0")) <= 0:
                        raise ValueError("Missing retry interval")
            result.busy_ms = (time.monotonic() - start) * 1000
    except (OSError, HTTPException, ValueError) as error:
        result.error = f"{path}: {type(error).__name__}"
        print(f"{path}: {error}", file=sys.stderr, flush=True)
    return result


def run(base, seconds, cycles, probe_interval, profile="detail", compact=False):
    before = wait_idle(base)
    capture_size = before["width"], before["height"]
    if profile != "detail" and profile not in before:
        raise SystemExit(f"This firmware does not advertise the {profile} preview in /status")
    settings = before if profile == "detail" else before[profile]
    size = settings["width"], settings["height"]
    path = "/stream" if profile == "detail" else f"/stream/{profile}"
    if compact:
        path += "?compact=1&crc=1"
    bins = [0] * seconds
    samples = []
    faults = Counter()

    def collect(future):
        sample = future.result()
        samples.append(sample)
        if sample.error:
            faults[sample.error] += 1

    start = time.monotonic()
    next_probe = start
    next_report = start + 60
    with ThreadPoolExecutor(max_workers=1) as worker:
        pending = None
        while time.monotonic() < start + seconds:
            try:
                with request(base, path) as stream:
                    expected = "multipart/mixed" if compact else "multipart/x-mixed-replace"
                    if stream.headers.get_content_type() != expected:
                        raise ValueError(f"Expected a {expected} response")
                    previous = b""
                    # Keep draining the original stream until its last concurrent
                    # probe (including the second-viewer check) has finished.
                    while time.monotonic() < start + seconds or pending is not None:
                        now = time.monotonic()
                        if pending is not None and pending.done():
                            collect(pending)
                            pending = None
                        if now >= start + seconds and pending is None:
                            break
                        if now >= next_report:
                            print(f"{int(now - start)} s, {sum(bins)} complete frames", file=sys.stderr, flush=True)
                            next_report += 60
                        if pending is None and next_probe <= now < start + seconds:
                            check_busy = not any(s.busy_ms is not None for s in samples)
                            pending = worker.submit(probe, base, capture_size, profile, check_busy)
                            next_probe = now + probe_interval
                        frame = read_part(stream, compact, previous, verify=compact)[0]
                        previous = frame[:1024] if compact else b""
                        if jpeg_size(frame) != size:
                            raise ValueError("Frame dimensions disagree with /status")
                        window = int(time.monotonic() - start)
                        if window < seconds:
                            bins[window] += 1
            except (OSError, HTTPException, ValueError) as error:
                faults["stream: " + type(error).__name__] += 1
                print(f"Interrupted stream: {error}", file=sys.stderr, flush=True)
                time.sleep(0.5)
        if pending is not None:
            collect(pending)

    try:
        after = wait_idle(base)
    except TimeoutError:
        faults["idle status: TimeoutError"] += 1
        after = None
    heap_samples = [after["free_internal_heap_bytes"]] if after else []
    successful_cycles = 0
    for _ in range(cycles):
        received = False
        try:
            with request(base, path) as stream:
                if jpeg_size(read_part(stream, compact, verify=compact)[0]) != size:
                    raise ValueError("Invalid first frame after reconnect")
                received = True
        except (OSError, HTTPException, ValueError) as error:
            faults["reconnect: " + type(error).__name__] += 1
        try:
            after = wait_idle(base)
            heap_samples.append(after["free_internal_heap_bytes"])
            successful_cycles += int(received)
        except TimeoutError:
            after = None
            faults["reconnect idle: TimeoutError"] += 1

    statuses = [s.status for s in samples if s.status is not None]
    counters = [before["frames_sent"]] + [s["frames_sent"] for s in statuses]
    if after:
        counters.append(after["frames_sent"])
    stable = [s for s in statuses if s["fps_5s"] > 0]
    signals = [s["wifi_rssi_dbm"] for s in statuses if s["wifi_rssi_dbm"] is not None]
    heaps = [s["free_internal_heap_bytes"] for s in statuses]
    status_times = [s.status_ms for s in samples if s.status_ms is not None]
    capture_times = [s.capture_ms for s in samples if s.capture_ms is not None]
    busy_times = [s.busy_ms for s in samples if s.busy_ms is not None]
    report = {
        "profile": profile,
        "compact_with_crc": compact,
        "size": size,
        "capture_size": capture_size,
        "jpeg_quality": settings["jpeg_quality"],
        "seconds": seconds,
        "probe_interval_seconds": probe_interval,
        "complete_frames": sum(bins),
        "client_fps": round(sum(bins) / seconds, 2),
        "one_second_bins_at_least_12_fps_pct": round(100 * sum(n >= 12 for n in bins) / seconds, 2),
        "one_second_fps_min": min(bins),
        "max_status_ms": round(max(status_times), 1) if status_times else None,
        "completed_captures": len(capture_times),
        "captures_at_least_2s": sum(ms >= 2000 for ms in capture_times),
        "p95_capture_ms": (
            round(sorted(capture_times)[math.ceil(0.95 * len(capture_times)) - 1], 1)
            if capture_times else None
        ),
        "max_capture_ms": round(max(capture_times), 1) if capture_times else None,
        "busy_http": 503 if busy_times else None,
        "busy_response_ms": round(max(busy_times), 1) if busy_times else None,
        "faults": dict(faults),
        "frame_counter_resets": sum(b < a for a, b in zip(counters, counters[1:])),
        "new_capture_failures": after["capture_failures"] - before["capture_failures"] if after else None,
        "rssi_dbm_min_max": [min(signals), max(signals)] if signals else None,
        "stream_heap_bytes_min_max": [min(heaps), max(heaps)] if heaps else None,
        "reconnect_cycles": cycles,
        "successful_reconnect_cycles": successful_cycles,
        "idle_heap_bytes_after_each_close": heap_samples,
    }
    for key in ("avg_jpeg_bytes", "avg_capture_ms", "avg_send_ms"):
        if stable:
            report["median_" + key] = round(statistics.median(s[key] for s in stable), 2)
    print(json.dumps(report, indent=2))
    failed = []
    if faults or report["frame_counter_resets"] or not (status_times and capture_times and busy_times):
        failed.append("Stream or concurrent HTTP checks failed")
    if any(ms >= 2000 for ms in status_times + capture_times + busy_times):
        failed.append("A concurrent HTTP request took at least 2 s")
    if report["new_capture_failures"]:
        failed.append("The camera reported a frame-acquisition failure")
    if sum(n >= 12 for n in bins) < math.ceil(seconds * 0.9):
        failed.append("Delivery fell below 12 FPS in more than 10% of the one-second windows")
    if failed:
        raise SystemExit("\n".join(failed))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("base", help="Camera address, e.g. http://192.168.1.42")
    parser.add_argument("--seconds", type=int, default=60)
    parser.add_argument("--profile", choices=("detail", "smooth", "low", "economy"), default="detail")
    parser.add_argument("--cycles", type=int, default=0, help="Additional open/close cycles after measurement")
    parser.add_argument("--compact", action="store_true", help="Reconstruct each frame and verify its camera CRC32")
    parser.add_argument("--probe-interval", type=int, default=10, help="Seconds between status and snapshot checks")
    args = parser.parse_args()
    if args.seconds < 1 or args.cycles < 0 or args.probe_interval < 1:
        parser.error("seconds and probe interval must be positive and cycles nonnegative")
    run(args.base.rstrip("/"), args.seconds, args.cycles, args.probe_interval, args.profile, args.compact)
