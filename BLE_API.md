# OpenPelletBridge Bluetooth: firmware update

Bluetooth LE only serves a firmware update, on the OpenPelletBridge board (the ESP32 DevKit firmware is built without Bluetooth). The firmware ([src/bleOta.h](src/bleOta.h), NimBLE-Arduino) runs one GATT service, and only on demand: the BLE stack takes about 50 KB of memory, too much to keep next to WiFi and the web app.

## When Bluetooth is on

| How | For how long |
|---|---|
| Press the button on the board 4 times (4× again: off) | 10 min |
| Web app: *Device* → Bluetooth | 10 min |
| `POST /api/bluetooth?active=true` ([api.md](docs/api.md#apibluetooth)) | 10 min |
| Telnet: *Device* → *Services* → Bluetooth | 10 min |
| By itself: WiFi not connected for 60 s | until WiFi is back |

The 10 min start again with every packet of an update; Bluetooth never switches off during an update. LED1 shows a **blue double flash** while it is on. A network update (espota, `/api/update`) stops Bluetooth and gives its memory to WiFi; it is then not available until the next restart. Bluetooth is off at every start.

## Connection

| Parameter | Value |
|---|---|
| Device name | `OpenPelletBridge` |
| Advertised service | `A1B20010-1234-5678-ABCD-EF0123456789` |
| MTU | 185 bytes |
| TX power | +9 dBm |
| Max simultaneous clients | 1 |
| Connection interval asked for | 7.5 – 15 ms, data length 251 bytes (the client may refuse) |

## Upload

With [scripts/ble_ota_upload.py](scripts/ble_ota_upload.py) (PlatformIO env `opb-s3-ble-ota`) or [ble_ota.py](ble_ota.py) (needs `pip install bleak`), with the API key of the controller (`GET /api/auth`) in `OPB_API_KEY`:

```bash
export OPB_API_KEY=<API key>
pio run -e opb-s3-ble-ota -t upload
# or
python ble_ota.py .pio/build/opb-s3/firmware.bin
```

The progress also shows in `GET /api/firmware` (`update`: source `Bluetooth`, bytes, percent, KB/s) and on the LEDs: LED1 red → green with the progress, LED2 a blue blip per 4 KB.

## OTA service

**Service UUID:** `A1B20010-1234-5678-ABCD-EF0123456789`

### OTA Control

| Field | Value |
|---|---|
| UUID | `A1B20011-1234-5678-ABCD-EF0123456789` |
| Properties | R, W, N |

Commands written by the client:

| Byte 0 | Bytes 1 – | Action |
|---|---|---|
| `0x01` | `uint32` LE firmware size, then the API key (ASCII) | Begin. Refused (`0xFF`) without the right key, or when the image does not fit |
| `0x02` | – | Commit. The device checks the image, answers `0x02` and restarts into the new firmware |
| `0x03` | – | Abort |

Notifications sent by the device:

| Value | Meaning |
|---|---|
| `0x01` | Ready: send the data |
| `0x02` | Success: firmware written, the device restarts |
| `0x03` | Aborted |
| `0x50 <pct>` | Progress: byte 1 is the percentage (0 – 100), every 4 KB written |
| `0xFF` | Error (wrong key, an image for another chip, a write error) |

### OTA Data

| Field | Value |
|---|---|
| UUID | `A1B20012-1234-5678-ABCD-EF0123456789` |
| Properties | W, WNR |

Stream the firmware binary here after the `0x01` notification, with Write No Response for speed. The first packet holds the image header: an image for the other chip (ESP32 vs ESP32-S3) is refused before anything is erased. Each flash sector is erased right before it is written. A disconnect during the upload aborts it.
