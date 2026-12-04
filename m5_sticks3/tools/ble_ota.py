"""Install a signed M5StickS3 application over BLE (Python 3.10+, bleak >= 1.0)."""
import argparse
import asyncio
import hashlib
import json
import re
import struct
import sys
import time
from pathlib import Path

try:
    from bleak import BleakClient, BleakScanner
    from bleak.exc import BleakError
except ImportError:
    BleakClient = None

SERVICE = "7f510010-1b15-4c63-9e37-7bd1c340c300"
CONTROL, DATA, STATUS = [SERVICE.replace("0010-", part) for part in ("0011-", "0012-", "0013-")]
BLOCK_SIZE = 1024


SLOT_SIZE = 0x3f0000


def inspect(image):
    if not 8192 <= len(image) <= SLOT_SIZE or len(image) % 4096:
        raise ValueError("Image does not fit the StickS3 OTA partition or lacks signature-sector alignment")
    if (image[0] != 0xe9 or image[12:14] != b"\x09\x00" or image[-4096:-4094] != b"\xe7\x02"
            or struct.unpack_from("<I", image, 32)[0] != 0xabcd5432):
        raise ValueError("Expected a signed ESP32-S3 application")
    product = image[80:112].partition(b"\0")[0]
    version = image[48:80].partition(b"\0")[0]
    if product != b"m5_sticks3" or not re.fullmatch(rb"(0|[1-9]\d*)(\.(0|[1-9]\d*)){2}", version):
        raise ValueError("Expected m5_sticks3 and a numeric three-part version")
    return version


async def status(client):
    return json.loads(bytes(await client.read_gatt_char(STATUS, use_cached=False)))


async def write_payload_size(client):
    if not sys.platform.startswith("linux"):
        return min(512, client.mtu_size - 3)

    characteristic = client.services.get_characteristic(DATA)
    size = characteristic.max_write_without_response_size
    # Some BlueZ releases omit the remote MTU property even after negotiation.
    # Bleak queries it via a temporary acquired FD, which it closes immediately.
    if size == 20:
        acquire = getattr(getattr(client, "_backend", None), "_acquire_mtu", None)
        if acquire is not None:
            try:
                await asyncio.wait_for(acquire(), timeout=5)
                size = client.mtu_size - 3
            except (BleakError, OSError, RuntimeError, asyncio.TimeoutError):
                pass
    return max(20, min(512, size))


class Transfer:
    def __init__(self, client, payload):
        self.client = client
        self.payload = payload
        self.req = 0

    async def command(self, op, payload):
        self.req = self.req % 255 + 1
        width = self.payload - 5
        for seq, offset in enumerate(range(0, len(payload), width)):
            part = payload[offset:offset + width]
            flags = int(offset == 0) | (2 if offset + len(part) == len(payload) else 0)
            frame = bytes((1, op, self.req, flags, seq)) + part
            try:
                await self.client.write_gatt_char(CONTROL, frame, response=True)
            except (BleakError, OSError):
                # The final write may have reached the worker despite a lost ATT response.
                if not flags & 2 or not self.client.is_connected:
                    raise
        deadline = time.monotonic() + 30
        while time.monotonic() < deadline:
            reply = await status(self.client)
            if reply["req"] == self.req:
                if reply["result"] != "ok":
                    raise ValueError(reply["result"])
                return reply
            await asyncio.sleep(0.025)
        raise TimeoutError("Device did not confirm the control operation")

    async def upload(self, image, version):
        meta = struct.pack("<I", len(image)) + hashlib.sha256(image).digest() + version
        job = (await self.command(1, meta))["job"]
        if not job:
            raise ValueError("Missing device job ID")
        for start in range(0, len(image), BLOCK_SIZE):
            end = min(start + BLOCK_SIZE, len(image))
            for offset in range(start, end, self.payload - 8):
                part = image[offset:min(end, offset + self.payload - 8)]
                await self.client.write_gatt_char(DATA, struct.pack("<II", job, offset) + part, response=True)
            ack = await self.command(2, struct.pack("<II", job, start))
            if ack["job"] != job or ack["received"] != end:
                raise ValueError("Unexpected job or committed offset")
            if end % (64 * BLOCK_SIZE) == 0 or end == len(image):
                print(f"{end}/{len(image)} bytes committed", flush=True)
        try:
            await self.command(3, struct.pack("<I", job))
        except (BleakError, OSError):
            pass  # Reboot may interrupt the reply. Require a matching confirmed job below.
        return job


async def main(address, binary):
    if address is None:
        devices = await BleakScanner.discover(timeout=8, return_adv=True)
        for device, ad in devices.values():
            name = ad.local_name or device.name or ""
            if name.startswith("M5StickS3-"):
                print(device.address, name)
        return
    if binary and binary.stat().st_size > SLOT_SIZE:
        raise ValueError("Image exceeds the StickS3 OTA slot size")
    image = binary.read_bytes() if binary else None
    version = inspect(image) if image is not None else None
    async with BleakClient(address, timeout=75, pair=True) as client:
        if client.services.get_service(SERVICE) is None:
            raise ValueError("OTA service missing. Install the USB baseline and refresh the host's GATT cache.")
        current = await status(client)
        print(json.dumps(current), flush=True)
        if image is None:
            return
        if tuple(map(int, version.split(b"."))) <= tuple(map(int, current["running"].split("."))):
            raise ValueError(f"Image version must be newer than {current['running']}")
        payload = await write_payload_size(client)
        print(f"Sending up to {payload - 8} firmware bytes per GATT write", flush=True)
        job = await Transfer(client, payload).upload(image, version)
    deadline = time.monotonic() + 90
    while time.monotonic() < deadline:
        await asyncio.sleep(1)
        try:
            async with BleakClient(address, timeout=8) as client:
                reply = await status(client)
        except (BleakError, OSError):
            continue
        if reply["job"] == job:
            if reply["state"] == "confirmed" and reply["running"] == version.decode():
                print(json.dumps(reply))
                return
            if reply["state"] in ("rolled_back", "failed", "canceled"):
                raise ValueError(reply)
    raise TimeoutError("New firmware has not been confirmed. Read device status before retrying.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--device", help="BLE address/identifier from discovery; omit to list devices")
    parser.add_argument("--image", type=Path, help="signed m5_sticks3.bin; omit to read authenticated status")
    args = parser.parse_args()
    if args.image and not args.device:
        parser.error("--image requires --device")
    if BleakClient is None:
        parser.exit(2, "Install the BLE dependency: python -m pip install 'bleak>=1.0'\n")
    try:
        asyncio.run(main(args.device, args.image))
    except (BleakError, OSError, ValueError) as exc:
        parser.exit(1, f"{exc}\n")
