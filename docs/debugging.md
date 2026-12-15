# Diagnostics and firmware updates

[← README](../README.md)

Tools to find out what the controller and the stove do: the serial link state, the live logs, crash information, and the firmware updates.

## Serial link to the stove

The Stove library keeps track of the link: after 2 transactions in a row that failed after all 3 attempts the link is **down**. Then every read and write fails at once without touching the bus (web routes answer `503 The stove does not answer`, `/api/health` `500`), and only the sensor task probes the state register every 5 s. One answer brings the link up again. `/api/state` → `serial.linkUp`, `serial.skipped`, `serial.transactions`; metrics `stove_serial_link_up`, `stove_serial_skipped_total`, `stove_serial_transactions_total`. Losing and regaining the stove are logged (`stove`: error / info).

## Live debugging

Two cursor based routes behind the web app's *Live debugging* card (Debug mode). Start with `since=0` and pass the `next` of each answer as the next `since`. `lost: true` means the cursor was older than the buffer and entries were overwritten; a cursor from before a restart starts again at the oldest entry.

`GET /api/log` returns the firmware log: everything the firmware writes to its serial port (`Serial`, UART0) (also ESP-IDF log output), each line prefixed with the time, from an 8 KB ring buffer in RAM. Output that precompiled libraries (WiFiManager, NimBLE) write to the UART themselves is not included. At most 4 KB per answer.

```bash
curl "http://openpelletbridge.local/api/log?since=0"
# {"from":0,"next":1834,"lost":false,"text":"14:02:11 Ready - firmware v1.1.0 for Piazzetta P220 M\n…"}
```

`/api/busmon` is the stove bus monitor: every read and write between the controller and the stove. It only records while it is watched: `POST ?enabled=true` starts it, every `GET` keeps it running for another 60 s, and it stops by itself 60 s after the last `GET` (or with `POST ?enabled=false`). At most 250 events per answer, 600 kept (about half a minute of traffic).

```bash
curl -X POST "http://openpelletbridge.local/api/busmon?enabled=true"
curl "http://openpelletbridge.local/api/busmon?since=0"
# {"active":true,"now":5023112,"from":0,"next":42,"lost":false,
#  "fields":["ms","write","eeprom","address","value","ok","attempts","text","tx","rx"],
#  "events":[[5022050,0,0,33,4,1,1,"Working","0021","00212504"],[5022101,1,1,125,21,1,1,"21 °C (setpoint room temp)","A07D1532","A07D15323215"], …]}
```

`ms` is the controller uptime (`now` is the uptime at the answer, to convert to clock time), `write` 1 = write, `eeprom` 1 = EEPROM (0 = RAM), `value` the value read or written, `ok` 0 = failed after all `attempts`, `text` what the value means (the same description as `Value_txt` in `/api/dump`; empty for an unknown register or a failed read), `tx` / `rx` the raw bytes of the (last) attempt as hex: `tx` sent (read `0021` = RAM, address 0x21; write `A07D1532` = 0x80 + EEPROM, address, value, checksum), `rx` received: the echo of `tx` followed by the stove's checksum and value (`00212504`). A shorter `rx` means a timeout.

**Log levels.** Firmware messages are tagged per module and level: `I [mqtt] connected to …`, `W [wifi] connection lost: BEACON_TIMEOUT (200)`. Each module prints up to its level (`off`, `error`, `warn`, `info`, `debug`; default `info`, `bus` `warn`), kept in NVS:

```bash
curl http://openpelletbridge.local/api/loglevel
# {"levels":{"sys":"info","wifi":"info","mqtt":"info","stove":"info","bus":"warn","update":"info","http":"info","history":"info"},"modules":[…]}
curl -X POST "http://openpelletbridge.local/api/loglevel?wifi=debug&bus=debug"
```

| Module | Messages |
|---|---|
| `sys` | start-up, restart reasons, SPIFFS use, clock (daylight saving changes, NTP lost / back; `debug`: every NTP sync), log level changes, telnet. Every 15 min a **health** line: uptime, free heap (lowest, largest block), WiFi signal, stove bus transactions / retries / failures, sensor cycle times and the longest wait for the bus; warnings for low memory, a noisy or failing bus and a weak WiFi signal |
| `wifi` | connection, IP, drops with the reason (`debug`: every failed reconnect attempt) |
| `mqtt` | connection with the broker's answer in words (wrong password, not reachable, …), connection lost, the command topic, Home Assistant discovery (number of entities), commands received, failed publishes. `debug`: every published topic and value |
| `stove` | every **write** to the stove with what it means and **who** did it (web/API with IP and route, MQTT command, Bluetooth app, telnet, or the controller itself); state changes with their duration and **probable cause** (power command and its source, timer program, energy saving with the room temperature, brazier cleaning, error); errors and when they clear; setting changes; low pellets; stove clock more than 60 s off NTP; remote control not heard for 30 min; slow sensor cycles and long waits for the bus. `debug`: measured values when they change (old -> new): temperatures, fumes (steps of 5 °C), actual flame power and room fan, fume fan start / stop / speed, auger, brazier cleaning countdown |
| `bus` | stove reads / writes that failed after all attempts (`debug`: failed attempts that were retried, and every frame while the bus frame debug of the telnet menu is on, Debug menu) |
| `update` | firmware updates (GitHub, upload, ArduinoOTA) |
| `http` | web server; requests refused for a missing API key (401), stove bus busy (503) and slow requests (> 5 s). `debug`: access log (method, path, parameters with secrets masked, client IP) and the duration of each request; the live log's own polling is left out |
| `history` | history files: what was found at start-up, failed writes |
| `ble` | Bluetooth: connections, commands received, BLE OTA (`debug`: subscriptions and notifications) |

**Log of the previous run.** The last 2 KB of the log are also kept in RTC memory, which survives a restart, a crash and a watchdog reset (not a power cut). After such a restart the live log starts with `===== log before the restart (<reason>) =====` and those lines, so you can see what happened just before.

**Core dump.** After a crash or task watchdog reset the ESP-IDF stores a core dump in flash (64 KB partition). At the next start the log shows `core dump of the crash: task …, PC 0x…, cause …, backtrace 0x… 0x…`. `GET /api/coredump` returns that summary, `?download=true` the raw dump, `DELETE` erases it. Decode with the `firmware.elf` of the same build (release asset `openpelletbridge-firmware.elf`, on the S3 board `openpelletbridge-opb-s3-firmware.elf`), step by step in [Finding a bug with the core dump](#finding-a-bug-with-the-core-dump):

```bash
curl -H "X-API-Key: <key>" -o coredump.bin "http://openpelletbridge.local/api/coredump?download=true"
esp-coredump info_corefile -t raw -c coredump.bin firmware.elf
xtensa-esp32-elf-addr2line -pfiaC -e firmware.elf 0x400d1234 0x400d5678   # only the backtrace
```

**Large answers.** The web app, the spec, `/api/state`, `/api/history`, `/api/events`, `/metrics` and the logs are sent in pieces; before each piece the controller checks that the client still takes data. A client that stops reading for 3 s (closed tab, weak WiFi) gets its connection closed (`W [http] …: the client took no data for 3 s - answer stopped`) instead of blocking the controller. The task watchdog (10 s) resets the controller when the main loop hangs anyway.

**Restart reason.** `/api/state` → `controller.resetReason` says why the controller last started: the ESP32 reset reason (`power on`, `software restart`, `crash (panic)`, `task watchdog`, `brown-out (supply voltage dropped)`, …) plus, for a restart the firmware did itself, what caused it (`firmware update from GitHub`, `restart requested (web app / API)`, `WiFi switch reverted`, …). After a crash or watchdog reset it also says where the loop task was (a breadcrumb in RTC memory: the step of the main loop, or the web request being handled) and, for the task watchdog, how long that step had been running and which task was running on each CPU, e.g. `task watchdog – loop task was in: http GET /api/dump (for 5.2 s); running: CPU0 IDLE0, CPU1 loopTask`. `controller.bootCount` and `controller.crashCount` (starts after a crash, watchdog or brown-out) are kept in NVS. Metrics: `esp32_boot_count`, `esp32_crash_count`, `esp32_reset_info{reason="…"}`, `esp32_wifi_disconnects_total`. `/api/wifi` has `disconnects` (drops of a working connection since the start) and `lastDisconnect` (`reason`, `code`, `secondsAgo`).

### Bus self-test

`GET /api/bus/test` sends one read (RAM 0x21, no retries, nothing is written) and tells the interface from the stove. The bus is one wire: the controller hears its own bytes back (the echo, on the OpenPelletBridge board through both optocouplers), then the stove's answer. The controller also runs it once at every start (log: `bus self-test (start): …`); the result is in `/api/state` `serial.selfTest` and in the web app under *Device* (expert), with a button to run it again.

```bash
curl http://openpelletbridge.local/api/bus/test
# {"result":"ok","ok":true,"interfaceOk":true,"text":"echo OK and the stove answers","sent":"0021","received":"00212100","echoMs":17,"value":0,"t":1797328502,"secondsAgo":0}
```

| `result` | Meaning |
|---|---|
| `ok` | echo and a valid answer |
| `noAnswer` | echo OK, the stove does not answer (stove without power, wrong wires?) |
| `noEcho` | nothing came back: interface or cable (not connected, optocoupler, polarity `BOARD_STOVE_UART_INVERT`) |
| `echoWrong` | something else came back: line stuck or polarity wrong |
| `echoShort` | the echo stopped halfway: a contact |
| `badAnswer` | echo OK, the answer has a wrong checksum (noise) |

`interfaceOk` is `true` when the echo came back correctly. `echoMs`: time until the echo was complete (2 bytes at 1200 baud 8N2 take ~18 ms). `received`: the raw bytes, the echo `0021` followed by the stove's checksum and value. While the link is down, `serial.problem` in `/api/state` says the same from the last failed command (`interface` / `stove` / `noise`), and the web app's header shows "no echo (cable / interface)" or "the stove does not answer".

## Network watchdog

Every 10 s the controller sends a round of 3 pings (1 s apart) to the gateway. One lost ping
does nothing: the network counts as down after 2 rounds in a row without any answer (6 lost
pings, about 20 s), or when WiFi has not been connected for that long. Then it repairs the
connection without restarting the controller (a restart cannot help when the network itself
is down and would only repeat):

1. at once: leave and join the network again (new DHCP lease)
2. 30 s later: restart the WiFi driver and join again
3. then restart the driver again after 1, 2, 5, 10, 10 … min

Gateways that never answer ping are ignored (the ping only counts after a first answer).
Every step is logged in the module `wifi` with the heap at that moment; the rounds without
answer before that only at debug level. `/api/wifi` (`watchdogRepairs`) and the metric
`esp32_wifi_watchdog_repairs_total` count the repairs.

**Gratuitous ARP every 15 s.** Some access points do not pass broadcasts from the LAN to WiFi clients (UniFi: *Block LAN to WLAN Multicast and Broadcast Data*, or multicast enhancement without proxy ARP). Once the router's ARP entry for the controller ages out, its ARP request ("who has 192.168.x.y?") never reaches the controller and nothing comes back any more, while the controller still sends fine. Seen 30/11/2026 on one access point: the gateway stopped answering 1 – 2 min after every reconnect, so the watchdog reconnected every 1 – 2 min (LED1 not green for a few seconds each time). The controller now announces its address every 15 s (lwIP's own gratuitous ARP is every 60 s, too slow for that router), which keeps the entry alive: 0 drops on the same access point since.

## Access point choice and roaming

Several access points with the same network name (UniFi, mesh): the Arduino default is a *fast scan*, which joins the first access point it finds with that name, channel by channel, not the strongest, and then stays there. The firmware joins with a scan of all channels and picks the strongest signal, also in the network settings the WiFi driver stores itself and uses when it reconnects ([src/setupWifi.h](../src/setupWifi.h)). The country code is `BE` with 802.11d (`OPB_WIFI_COUNTRY`).

The ESP32 does not move to a better access point by itself, and the 802.11k/v support for steering by the access point (UniFi *BSS Transition*) is not built into the ESP-IDF of Arduino-ESP32 2.0. So the firmware roams itself: while the signal is below −70 dBm it scans every 5 min, and when an access point with the same name is at least 8 dB stronger it reconnects (a few seconds without network). `/api/wifi` shows `roams` and `lastRoam`; `/api/wifi/scan` lists every access point of the current network (`accessPoints`: BSSID, signal, channel, current). A roam is logged in the module `wifi`, and does not count as a drop.

## Finding a bug with the core dump

The summary in the log already names the crashing task and the program counters of its call stack; the ELF file of the same build turns those into function names and source lines.

1. **Note the crash.** After the restart the live log shows, for example:
   `E [sys] core dump of the crash: task loopTask, PC 0x400d8a1c, cause 28, backtrace 0x400d8a19 0x400d9b2e 0x400e1f04`.
   `GET /api/coredump` returns the same, plus `thisBuild`: `true` when the dump comes from the firmware that is running now.
2. **Get `firmware.elf` of exactly that build.** For a release: the asset of the board (`gh release download v1.5.0 -p openpelletbridge-firmware.elf`, S3 board: `-p openpelletbridge-opb-s3-firmware.elf`); releases up to v1.4.x have it only as the CI artifact `openpelletbridge-elf-<version>` of the run that built the tag (`gh run download <run-id> -n openpelletbridge-elf-v1.1.7`). For your own build: `.pio/build/<env>/firmware.elf`, as long as you did not rebuild after flashing. Another build gives wrong function names.
3. **Quick look: the backtrace.**
   ```bash
   ~/.platformio/packages/toolchain-xtensa-esp32/bin/xtensa-esp32-elf-addr2line -pfiaC -e firmware.elf 0x400d8a19 0x400d9b2e 0x400e1f04
   # example output (one line per address):
   # 0x400d8a19: pelletsJson(ArduinoJson::JsonObject, bool) at src/pellets.h:112
   # 0x400d9b2e: getStatus() at src/status.h:101
   ```
   The first line is where it crashed, the next ones who called it.
4. **Full analysis: all tasks, registers, variables.**
   ```bash
   curl -H "X-API-Key: <key>" -o coredump.bin "http://openpelletbridge.local/api/coredump?download=true"
   pip install esp-coredump
   esp-coredump info_corefile -t raw -c coredump.bin firmware.elf   # every task with its call stack
   esp-coredump dbg_corefile  -t raw -c coredump.bin firmware.elf   # gdb: bt, frame <n>, info locals, p <variable>
   ```
5. **Read the cause** (`cause`, Xtensa exception): 28 *LoadProhibited* and 29 *StoreProhibited* = reading or writing through a bad pointer (often null: look for a pointer or an index in the crashing line); 0 *IllegalInstruction* = a jump to a bad address (corrupted stack or function pointer); 3 *LoadStoreError* = wrong access to flash / IRAM. A task watchdog reset is not an exception: the dump then shows the task that was running when the watchdog fired (often `IDLE`), so use `info_corefile` to see where `loopTask` was waiting, together with the breadcrumb in `resetReason`.
6. **Erase it** when done (`DELETE /api/coredump`), so the next crash is not mixed up with this one. A new crash overwrites the dump anyway; a brown-out or power cut writes none.

## `POST /api/update`

Installs new firmware over HTTP. The image is streamed in one request and written to the OTA partition while it arrives, which is several times faster than ArduinoOTA (espota sends 1 KB at a time and waits for an acknowledgement after every block). The controller restarts after a successful update; the stove is not affected.

Send the `firmware.bin` as multipart field `firmware`. The request always needs the API key (`X-API-Key` / `Authorization: Bearer`), also when the key is not required for other routes. The fixed OTA password of older firmware (`X-OTA-Password`, in `platformio.ini`) is gone: it was public in this repository. ArduinoOTA and the Bluetooth OTA also use the API key as password.

```bash
curl -H "X-API-Key: <key>" -F "firmware=@.pio/build/esp32doit-devkit-v1-http/firmware.bin" http://openpelletbridge.local/api/update
# {"result":"success","bytes":1608157,"restarting":true}
```

Errors: `401` (no valid key), `500` with `result` describing the failure (nothing is activated, the current firmware keeps running). The web app has an *Upload OpenPelletBridge firmware* button under *Device* (expert mode).

**Wrong chip.** An ESP32 image does not run on the ESP32-S3 board and the other way round. Every update path (`POST /api/update`, the GitHub install, espota, Bluetooth OTA) reads the image header from the first bytes, before anything is erased or written ([src/fwImage.h](../src/fwImage.h)): magic `0xE9`, `chip_id` at offset 12 (ESP32 `0x0000`, ESP32-S3 `0x0009`) against the running chip, and the app descriptor at offset 32, which a factory image (bootloader first) does not have. A wrong image ends right away:
`500 {"result":"failed - wrong chip: image for ESP32-S3, this controller is ESP32 - use openpelletbridge-firmware.bin"}` (or `not an app image (a factory image?) - use …`); the log has `image refused: …`. espota then fails with `End failed`, Bluetooth OTA answers `0xFF`. The ESP-IDF would refuse it too, but only at the very end (`esp_ota_end` → `esp_image_verify`: "mismatch chip ID"), after the whole upload and after the other app slot was erased and written. The web app checks the header of the chosen file before it uploads anything.

## `/api/firmware`

New versions are published as [GitHub releases](https://github.com/netdata-be/PalletHeater-REST-API/releases) (see [CI and releases](development.md#ci-and-releases)). The controller looks up the latest release (`releases/latest`: no drafts or pre-releases) automatically (`autoCheck`, on by default) or on request. With HTTPS on it checks once, right at start-up before HTTPS reserves its TLS buffers; with HTTPS off 2 minutes after start-up and then once a day (the check needs the memory of the HTTPS buffers, see [`/api/https`](api.md#apihttps)). It **never installs on its own**: `action=install` downloads the asset of its own board over HTTPS (see below), checks it against the SHA-256 GitHub publishes for that asset (`digest` in the release API; a different image is refused and not installed), the ESP-IDF verifies the image before it is made bootable, and the controller restarts. Settings (NVS) are kept; the stove is not affected.

**One asset per board.** A release carries the images of both boards; the controller picks only its own (`pc::firmwareAssetRank` with the board name, [lib/pelletcore](../lib/pelletcore/src/pelletcore.h)):

| Board (`board`) | Asset it installs |
|---|---|
| `esp32-devkit` | `openpelletbridge-firmware.bin` (or `palletheater-firmware.bin` of releases up to v1.0.0) |
| `opb-s3` | `openpelletbridge-opb-s3-firmware.bin` only |

The DevKit name stays as it is: the firmware in the field (up to v1.4.x) compares the asset name exactly with `openpelletbridge-firmware.bin`, so it never takes the S3 image. A release without the asset of this board gives `assetAvailable: false`, `asset: null` and `lastError` `release v1.5.0 has no openpelletbridge-opb-s3-firmware.bin`. Should a wrong image get through anyway, the chip check of the download stops it (see [Wrong chip](#post-apiupdate)).

HTTPS to GitHub is verified against the root CAs in [certs/x509_crt_bundle.bin](../certs/x509_crt_bundle.bin): only the roots GitHub uses (USERTrust ECC for `api.github.com` / `github.com`, ISRG Root X1 for the release downloads) and a few more of the same and other big CAs as margin, listed in [certs/ca_roots.pem](../certs/ca_roots.pem) (4 KB instead of 54 KB for the whole Mozilla store). Regenerate with [scripts/gen_ca_bundle.py](../scripts/gen_ca_bundle.py); if GitHub moves to another CA and the check fails with a certificate error, add its root there. The check needs a valid clock (NTP).

```bash
curl http://openpelletbridge.local/api/firmware
# {"current":"v1.0.0","devBuild":false,"repo":"netdata-be/PalletHeater-REST-API","board":"esp32-devkit","state":"idle","autoCheck":true,
#  "latest":"v1.1.0","published":"2026-11-20T10:00:00Z","releaseUrl":"https://github.com/…/releases/tag/v1.1.0",
#  "assetAvailable":true,"asset":"openpelletbridge-firmware.bin","updateAvailable":true,"checkedSecondsAgo":42,"lastError":null,"lastInstall":null}

curl -X POST "http://openpelletbridge.local/api/firmware?action=check"     # {"result":"started",…}
curl -X POST "http://openpelletbridge.local/api/firmware?action=install"   # {"result":"started",…}
curl -X POST "http://openpelletbridge.local/api/firmware?autoCheck=false"
```

| Field | Meaning |
|---|---|
| `current` | Running version (`git describe` at build time) |
| `devBuild` | The running version is not exactly a release tag (commits after the tag, uncommitted changes or no tag at all). A build without a tag is never offered an update; install a release over it with `action=install&force=true`. |
| `board` | `esp32-devkit` or `opb-s3`: decides which release asset is installed |
| `asset` | The asset chosen from `latest` for this board; `null` when the release has none (`lastError` names the missing one) |
| `assetSha256` | Its SHA-256 from the release, checked after the download; `null` when GitHub gives none (then only the image check of the ESP-IDF) |
| `state` | `idle`, `checking`, `downloading`, `restarting` or `error` (`lastError`) |
| `progress` | `{done,total}` bytes while downloading |
| `bootInstall`, `phase` | Only from the minimal server during the download after the restart (see below): `true`, and `connecting`, `downloading`, `installing`, `restarting` or `failed` |
| `updateAvailable` | `latest` is newer than `current` and has the firmware asset |
| `install` | What installing `latest` would do: `update` (newer), `reinstall` (same version), `downgrade` (older than this build, e.g. a development build made after that release: the web app then offers *Back to vX*), `unknown` (this build has no release version) |
| `ahead`, `dirty` | For a version from `git describe`: commits after the release tag, and uncommitted changes in the build |
| `lastInstall` | Last update through this route, e.g. `v1.0.0 -> v1.1.0` |
| `lastAttempt` | Last step of an install that did not finish (the controller restarted or was powered off during it) or failed (`failed: …`), with free heap, largest heap block, WiFi signal and uptime at that moment. Kept in NVS, so it survives a power cut; removed when an install succeeds. Logged at the next start. |
| `freeHeap`, `largestBlock` | Memory now. The check needs about 45 KB free with a 20 KB block; the download (after the restart, see below) 70 KB with a 32 KB block, waited for up to 15 s. With less, check or install is refused ("restart the controller and try again") instead of risking a hang. |

### Rollback of an update that does not start

Every way of updating (GitHub, `POST /api/update`, espota, Bluetooth) ends the same way: the new firmware starts **on trial**. It is confirmed once it has run 2 minutes with WiFi connected. A restart before that (crash, watchdog reset, power cut) makes the bootloader start the previous firmware again, which logs `the update to … did not start properly and was rolled back` and shows it in `rolledBack` (and in the web app and telnet) until the next update. Without WiFi for 10 minutes after an update the controller goes back to the previous firmware by itself: a controller that cannot be reached right after an update most likely has a broken update. Starting another update during the trial confirms the running firmware first. Implemented in [src/otaVerify.h](../src/otaVerify.h); tested on 23/11/2026 with a build that crashes on purpose 30 s into its trial (`-DOTA_ROLLBACK_TEST`, crashes only once so a bootloader without rollback would not loop): the controller came back on the previous firmware. Rollback needs the bootloader of the Arduino-ESP32 2.0.17 framework (`CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE`); a controller flashed over USB with this project has it.

| Field | Meaning |
|---|---|
| `trial` | The running firmware is on trial (`trialSecondsLeft` until it is confirmed with WiFi) |
| `rolledBack` | Version of the last update that did not start properly and was rolled back, `null` if none (cleared by the next successful update) |

**Install from GitHub = check, restart, download.** `action=install` checks GitHub, notes the download in NVS and restarts the controller. Right after the restart, once WiFi is connected and before anything else starts (Bluetooth, the web server, HTTPS, MQTT, telnet, the stove task), `fwBootInstall()` gets the time over NTP, downloads the image in a task of its own and restarts again: into the new firmware (on trial, see below) or, when the download failed, into the old one, which shows the error in `lastError` and `lastAttempt`. One attempt: the note is removed before the download starts.

What protects it: an image for the other chip is refused from its first bytes ([Wrong chip](#post-apiupdate)); the old firmware stays in its partition and stays the one that starts until the new image is complete and verified (`Update.end`: size, checksum, SHA-256); only then is the other partition made bootable. So a download that fails, stalls (no data for 20 s) or hangs ends in a restart into the old firmware, with nothing to roll back. A hang is caught twice: `setup()`, which runs the minimal server meanwhile, is watched by the task watchdog (10 s, then a restart), and it watches the download task itself: no progress (bytes or step) for 90 s and it restarts into the old firmware. A crash or power cut during the download also starts the old firmware (`lastAttempt` shows the last step), and the download is not tried again. A new firmware that does crash or loses WiFi after the switch goes back by the rollback below. Why: in the running firmware the TLS session (about 50 KB) did not fit next to the rest. Started with 88 KB free, the download fell to 21 KB with a largest block of 2 KB; with MQTT, telnet and the bus reads paused it went from 78 KB to 14 KB; each time the WiFi driver had no receive buffers left and the download stalled at a few percent (24/11/2026). After the restart the same download keeps 60 – 74 KB free (largest block 35 – 53 KB) and takes about 30 s for 1.8 MB; the whole install about 70 s.

During that download a minimal web server answers on port 80: the status page (`/`, `/app`, `/update`), `GET /api/firmware` with `bootInstall`, `phase` and the progress (no API key), and `503 Firmware update in progress` with `Retry-After: 30` for every other route. The web app opens the status page **`/update?to=<tag>&lang=nl|en`** after *Install*; it is served by the running firmware too and shows the steps: the controller restarts, restarted, downloading (progress bar), installing and restarting, done (back to the app). It reads the API key from the web app's storage. In the running firmware every web request except `/api/firmware`, `/api/health` and `/update` gets the same `503` during the check and the restart (`/` and `/app` a small page that reloads every 15 s); building large answers then starved the TLS session (core dump 23/11/2026).

The log gets a line every 5 s during the download with the progress, the speed and the free memory (now and the lowest of those 5 s); a failed download says where it stopped and how low the memory went. A firmware upload (`POST /api/update`) or espota disconnects MQTT and telnet and pauses the bus reads while it runs; they come back by themselves when it fails. The web server also reads a request line with a 2 s timeout (the library left 5 s from the previous answer: a request that came in only partly during the download kept the loop task 10 s, the task watchdog limit).

`action=install` without `force` is refused (`400`) when there is no newer release; `409` while a check or update is already running. Poll `GET` to follow the progress, or open `/update`; the controller answers only through the minimal server above between the two restarts. The web app shows this under *Device* → *OpenPelletBridge firmware*.
