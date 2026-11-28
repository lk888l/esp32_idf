"""Compare lossless representations of the same JPEGs from a camera stream."""

import argparse
import json
import math
import time
import zlib

from verify_preview import jpeg_size, read_part, request, wait_idle


def measure(base, profile, count, compact, verify):
    path = '/stream' if profile == 'detail' else '/stream/' + profile
    if compact:
        path += '?compact=1&crc=1' if verify else '?compact=1'
    wait_idle(base)
    before = time.monotonic()
    frames = []
    arrivals = []
    prefix_bytes = 0
    transfer_bytes = 0
    equivalent_plain_bytes = 0
    with_prefix = 0
    with request(base, path) as response:
        mime = 'multipart/mixed' if compact else 'multipart/x-mixed-replace'
        if response.headers.get_content_type() != mime:
            raise ValueError(f'Expected {mime} response')
        for _ in range(count):
            previous = frames[-1] if frames else b''
            frame, prefix, transferred, plain = read_part(response, compact, previous, verify)
            arrivals.append(time.monotonic())
            frames.append(frame)
            prefix_bytes += prefix
            transfer_bytes += transferred
            equivalent_plain_bytes += plain
            with_prefix += bool(prefix)
    sizes = {jpeg_size(frame) for frame in frames}
    if len(sizes) != 1:
        raise ValueError('Stream changed resolution')
    total = sum(map(len, frames))
    gaps = sorted((b - a) * 1000 for a, b in zip(arrivals, arrivals[1:]))
    report = {
        'profile': profile, 'compact': compact, 'resolution': sizes.pop(), 'frames': count,
        'crc_checked_frames': count if verify else 0, 'frames_with_prefix': with_prefix,
        'jpeg_bytes': total, 'payload_bytes': total - prefix_bytes,
        'payload_saved_pct': round(100 * prefix_bytes / total, 2),
        'multipart_bytes_including_headers': transfer_bytes,
        'same_frames_plain_multipart_bytes': equivalent_plain_bytes,
        'multipart_saved_pct': round(100 * (1 - transfer_bytes / equivalent_plain_bytes), 2),
        'fps_after_first_frame': round((count - 1) / (arrivals[-1] - arrivals[0]), 2) if gaps else None,
        'first_frame_ms': round((arrivals[0] - before) * 1000, 1),
        'p95_interarrival_ms': round(gaps[math.ceil(0.95 * len(gaps)) - 1], 1) if gaps else None,
        'zlib': {},
    }

    for level in (1, 6):
        encode_ns = decode_ns = encoded = 0
        for frame in frames:
            start = time.process_time_ns()
            compressed = zlib.compress(frame, level)
            middle = time.process_time_ns()
            decoded = zlib.decompress(compressed)
            end = time.process_time_ns()
            if decoded != frame:
                raise ValueError('Lossless round trip failed')
            encoded += len(compressed)
            encode_ns += middle - start
            decode_ns += end - middle
        report['zlib'][level] = {
            'bytes': encoded,
            'saved_pct': round(100 * (1 - encoded / total), 2),
            'host_compress_ms_per_frame': round(encode_ns / 1e6 / count, 3),
            'host_decompress_ms_per_frame': round(decode_ns / 1e6 / count, 3),
        }
    print(json.dumps(report, indent=2))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('base', help='Camera address, e.g. http://192.168.1.42')
    parser.add_argument('--profile', choices=('detail', 'smooth', 'low', 'economy'), default='smooth')
    parser.add_argument('--frames', type=int, default=60)
    parser.add_argument('--compact', action='store_true', help='Receive the prefix-compressed stream')
    parser.add_argument('--crc', action='store_true', help='Check every reconstructed frame against its board CRC32')
    args = parser.parse_args()
    if args.frames <= 0:
        parser.error('--frames must be positive')
    if args.crc and not args.compact:
        parser.error('--crc requires --compact')
    measure(args.base.rstrip('/'), args.profile, args.frames, args.compact, args.crc)
