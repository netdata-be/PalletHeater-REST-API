#!/usr/bin/env python3
"""
BLE OTA upload for OpenPelletBridge.

Usage:
    pip install bleak
    export OPB_API_KEY=<API key of the controller, GET /api/auth>
    python ble_ota.py .pio/build/esp32doit-devkit-v1-ble-ota/firmware.bin

Protocol:
    CTRL write 0x01 + uint32LE(size) + API key → NOTIFY 0x01 ready | 0xFF error (also a wrong key)
    DATA write uint32LE(offset) + <chunk>
                                      → NOTIFY 0x50 <pct%> and 0x51 uint32LE(bytes written) every 4 KB and at
                                        the end (flow control: never more than WINDOW bytes ahead of 0x51)
                                      → NOTIFY 0x52 uint32LE(offset): a packet got lost, send again from there
    CTRL write 0x02                   → NOTIFY 0x02 success (device reboots) | 0xFF error
    CTRL write 0x03                   → abort
"""

import asyncio
import os
import struct
import sys
import time
from bleak import BleakClient, BleakScanner

DEVICE_NAME  = "OpenPelletBridge"
OTA_SVC_UUID = "a1b20010-1234-5678-abcd-ef0123456789"
CTRL_UUID    = "a1b20011-1234-5678-abcd-ef0123456789"
DATA_UUID    = "a1b20012-1234-5678-abcd-ef0123456789"
CHUNK_SIZE   = 176        # + 4 bytes offset: one ATT packet with an MTU of 185 (write without response is not split)
WINDOW       = 8 * 1024   # bytes sent but not yet confirmed written by the device (0x51)


async def ota_upload(firmware_path: str) -> None:
    key = os.environ.get("OPB_API_KEY", "").strip()
    if not key:
        print("ERROR: set OPB_API_KEY to the API key of the controller (GET /api/auth)")
        sys.exit(1)
    with open(firmware_path, "rb") as f:
        firmware = f.read()
    total = len(firmware)
    print(f"Firmware: {firmware_path}  ({total:,} bytes)")

    print(f"Scanning for '{DEVICE_NAME}'...")
    device = await BleakScanner.find_device_by_name(DEVICE_NAME, timeout=10)
    if device is None:
        print("ERROR: device not found. Is it powered on and advertising?")
        sys.exit(1)
    print(f"Found {device.name} [{device.address}]")

    async with BleakClient(device) as client:
        try:
            await client.request_mtu(517)
        except Exception:
            pass  # not all platforms expose this

        ready  = asyncio.Event()
        done   = asyncio.Event()
        failed = asyncio.Event()
        acked  = [0]                  # bytes the device confirmed (0x51)
        resend = [None]               # offset the device asks again (0x52)
        gaps   = [0]
        moved  = asyncio.Event()      # a new confirmation came in

        def on_ctrl(_, data: bytearray) -> None:
            if not data:
                return
            code = data[0]
            if code == 0x01:
                ready.set()
            elif code == 0x02:
                done.set()
            elif code == 0x03:
                print("\nOTA aborted by device.")
                failed.set()
            elif code == 0x50 and len(data) >= 2:
                pass  # percentage; the byte count below is what the loop follows
            elif code == 0x51 and len(data) >= 5:
                acked[0] = struct.unpack("<I", bytes(data[1:5]))[0]
                moved.set()
            elif code == 0x52 and len(data) >= 5:
                resend[0] = struct.unpack("<I", bytes(data[1:5]))[0]
                gaps[0] += 1
                moved.set()
            elif code == 0xFF:
                print("\nERROR reported by device.")
                failed.set()

        await client.start_notify(CTRL_UUID, on_ctrl)

        # START
        start_cmd = bytes([0x01]) + struct.pack("<I", total) + key.encode()
        await client.write_gatt_char(CTRL_UUID, start_cmd, response=True)
        try:
            await asyncio.wait_for(ready.wait(), timeout=8.0)
        except asyncio.TimeoutError:
            print("ERROR: device did not acknowledge start.")
            sys.exit(1)
        print("OTA session open, uploading…")

        # DATA, at most WINDOW bytes ahead of what the device confirmed it wrote
        chunk_size = min(CHUNK_SIZE, max(16, (getattr(client, "mtu_size", 23) or 23) - 3 - 4))
        offset, t0 = 0, time.monotonic()
        while offset < total:
            if failed.is_set():
                sys.exit(1)
            if resend[0] is not None:          # the device lost a packet: from there again
                offset, resend[0] = resend[0], None
            while offset - acked[0] >= WINDOW and not failed.is_set() and resend[0] is None:
                moved.clear()
                try:
                    await asyncio.wait_for(moved.wait(), timeout=10.0)
                except asyncio.TimeoutError:
                    print(f"\nERROR: no progress from the device for 10 s (sent {offset:,}, written {acked[0]:,} B).")
                    sys.exit(1)
            if resend[0] is not None:
                continue
            chunk = firmware[offset : offset + chunk_size]
            await client.write_gatt_char(DATA_UUID, struct.pack("<I", offset) + chunk, response=False)
            offset += len(chunk)
            secs = max(time.monotonic() - t0, 0.001)
            print(f"\r  uploading… {acked[0] * 100 // total:3d}%  ({acked[0]:,}/{total:,} B written, {acked[0] / 1024 / secs:.1f} KB/s, {gaps[0]} resent)", end="", flush=True)

        if failed.is_set():
            sys.exit(1)

        # END: only once the device wrote every byte (a commit overtakes data still on its way);
        # a packet lost at the very end: send the rest again
        while acked[0] < total and not failed.is_set():
            if resend[0] is not None:
                offset, resend[0] = resend[0], None
                while offset < total and resend[0] is None:
                    chunk = firmware[offset : offset + chunk_size]
                    await client.write_gatt_char(DATA_UUID, struct.pack("<I", offset) + chunk, response=False)
                    offset += len(chunk)
                continue
            moved.clear()
            try:
                await asyncio.wait_for(moved.wait(), timeout=3.0)
            except asyncio.TimeoutError:
                # nothing came: ask by sending the first missing packet again
                resend[0] = acked[0] if acked[0] < total else None
                if resend[0] is None:
                    break
        if failed.is_set():
            sys.exit(1)
        print("\nAll data written, waiting for verification…")
        await client.write_gatt_char(CTRL_UUID, bytes([0x02]), response=True)
        try:
            await asyncio.wait_for(done.wait(), timeout=15.0)
        except asyncio.TimeoutError:
            print("ERROR: timeout waiting for OTA completion.")
            sys.exit(1)

        if failed.is_set():
            print("OTA failed.")
            sys.exit(1)

        print("OTA successful — device is rebooting.")


if __name__ == "__main__":
    if len(sys.argv) != 2:
        print(f"Usage: python {sys.argv[0]} <firmware.bin>")
        sys.exit(1)
    asyncio.run(ota_upload(sys.argv[1]))
