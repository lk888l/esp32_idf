#!/usr/bin/env python3
"""Install a newer signed StickS3 application over Wi-Fi and check A/B activation.

Requires pyserial, the device USB console, and an IP route to its AP or STA.
The test reserves both temporary Web sessions during its ownership check.
It overwrites the inactive application slot and reboots after the upload.
"""

import argparse
import contextlib
import hashlib
import http.client
import json
import re
import struct
import time
from pathlib import Path
from urllib.parse import urlsplit

from radio_serial_test import CheckFailed, Console, require


def image_manifest(data):
    require(len(data) >= 288 and data[0] == 0xe9 and struct.unpack_from('<H', data, 12)[0] == 9,
            'expected an ESP32-S3 application')
    require(struct.unpack_from('<I', data, 32)[0] == 0xabcd5432 and
            data[80:112].split(b'\0', 1)[0] == b'm5_sticks3', 'wrong application project')
    version = data[48:80].split(b'\0', 1)[0].decode('ascii')
    require(re.fullmatch(r'(0|[1-9]\d*)\.(0|[1-9]\d*)\.(0|[1-9]\d*)', version),
            'expected a three-part application version')
    return {'size': len(data), 'sha256': hashlib.sha256(data).hexdigest(), 'version': version}


class Device:
    def __init__(self, url):
        endpoint = urlsplit(url)
        require(endpoint.scheme == 'http' and endpoint.hostname and not endpoint.username and
                not endpoint.password and endpoint.path in ('', '/') and not endpoint.query,
                'expected a device HTTP base URL')
        self.host, self.port = endpoint.hostname, endpoint.port or 80

    def request(self, path, body=None, token=None, expected=200, reason=None, timeout=10):
        headers = {}
        method = 'GET' if body is None else 'POST'
        if isinstance(body, dict):
            headers['Content-Type'] = 'application/json'
            body = json.dumps(body, separators=(',', ':')).encode()
        elif body:
            headers['Content-Type'] = 'application/octet-stream'
        if token:
            headers['Authorization'] = 'Bearer ' + token
        connection = http.client.HTTPConnection(self.host, self.port, timeout=timeout)
        try:
            connection.request(method, '/api/v1/' + path, body=body, headers=headers)
            response = connection.getresponse()
            result = json.loads(response.read())
            require(response.status == expected, f'{path.split("?")[0]} returned HTTP {response.status}')
            if reason:
                require(result.get('error') == reason, f'{path.split("?")[0]} rejection reason mismatch')
            return result
        finally:
            connection.close()


def test(args):
    image = args.image.read_bytes()
    manifest = image_manifest(image)
    with contextlib.closing(Console(args.port, 8)) as console:
        console.ready()
        radio = console.success('status')
        address = radio.get('ip') or radio.get('ap_ip')
        require(address or args.url, 'no active Wi-Fi address on device')
        device = Device(args.url or 'http://' + address)
        before = device.request('ota/status')
        require(not before['busy'], 'device has an active OTA job')
        candidate = manifest['version']
        require(tuple(map(int, candidate.split('.'))) > tuple(map(int, before['running'].split('.'))),
                f'choose a version newer than {before["running"]}')
        print(f'Running {before["running"]} in {before["slot"]}, testing {candidate}', flush=True)
        device.request('ota/begin', manifest, expected=401, reason='unauthorized')

        with contextlib.ExitStack() as sessions:
            def pair():
                code = console.success('web.pair')['code']
                token = device.request('session', {'code': code})['session']

                def release():
                    with contextlib.suppress(OSError, http.client.HTTPException, CheckFailed):
                        device.request('session', {'op': 'revoke'}, token, timeout=2)
                sessions.callback(release)
                return token

            owner, other = pair(), pair()
            job = device.request('ota/begin', manifest, owner)['job']
            path = f'ota/chunk?job={job}'
            device.request(path + '&offset=0', image[:1], other, 409, 'wrong_job')
            device.request(path + '&offset=1', image[:1], owner, 409, 'wrong_offset')
            require(device.request(path + '&offset=0', image[:512], owner)['received'] == 512,
                    'partial chunk acknowledgement mismatch')
            device.request(f'ota/cancel?job={job}', b'', owner)
            canceled = device.request('ota/status')
            require(canceled['job'] == job and canceled['state'] == 'canceled' and
                    canceled['slot'] == before['slot'], 'partial job cancellation failed')
            print('PASS authentication, session ownership, offsets and cancellation', flush=True)

            job = device.request('ota/begin', manifest, owner)['job']
            for offset in range(0, len(image), 16384):
                block = image[offset:offset + 16384]
                receipt = device.request(f'ota/chunk?job={job}&offset={offset}', block, owner, timeout=40)
                require(receipt['received'] == offset + len(block), 'chunk acknowledgement mismatch')
            print(f'Transferred and acknowledged {len(image)} bytes', flush=True)
            # The new boot can close the socket just before the response arrives.
            with contextlib.suppress(ConnectionError, http.client.RemoteDisconnected):
                device.request(f'ota/finish?job={job}', b'', owner, timeout=40)
            deadline = time.monotonic() + 100
            while time.monotonic() < deadline:
                time.sleep(1)
                try:
                    after = device.request('ota/status', timeout=3)
                except (OSError, http.client.HTTPException):
                    continue
                if after['job'] != job:
                    continue
                require(after['state'] not in ('rolled_back', 'failed', 'canceled'),
                        'device reports ' + after['state'] + ' ' + after['error'])
                if after['state'] == 'confirmed':
                    require(after['running'] == candidate and {after['slot'], before['slot']} == {'ota_0', 'ota_1'},
                            'version or active slot did not change as expected')
                    print(f'PASS confirmed {after["running"]} in {after["slot"]}', flush=True)
                    return
            raise CheckFailed('timed out waiting for confirmed first boot')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--port', default='/dev/ttyACM1')
    parser.add_argument('--url', help='override detected STA or AP base URL, e.g. http://192.168.4.1')
    parser.add_argument('--image', required=True, type=Path, help='newer signed m5_sticks3.bin')
    try:
        test(parser.parse_args())
    except (OSError, http.client.HTTPException, ValueError, CheckFailed) as error:
        raise SystemExit('FAIL ' + str(error))
