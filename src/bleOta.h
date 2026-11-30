#pragma once
// Bluetooth LE: only a firmware update (the OTA service below), and only on demand. The BLE
// stack costs ~50 KB of heap while it runs (S3 board: 80 -> 50 KB free), too much next to WiFi
// and the web app, so it is off unless:
//   - started by hand: the button 4x, POST /api/bluetooth?active=true, the telnet menu;
//   - WiFi has not been connected for 60 s (recovery: flash a firmware without a network).
// It stops by itself 10 min after the start (or after the last update packet), or once WiFi is
// back when it was started for the lack of it; never during an update. The DevKit is built
// without Bluetooth (OPB_BLUETOOTH=0): the calls below are empty there.
//
// OTA protocol (scripts/ble_ota_upload.py, ble_ota.py, BLE_API.md):
//   1. Client writes CTRL: 0x01 + uint32_t LE firmware size + API key (ASCII, /api/auth)
//                                                           -> NOTIFY 0x01 (ready) | 0xFF (error, also a wrong key)
//   2. Client writes DATA packets (WRITE_NR): uint32 LE offset + data
//                                                           -> NOTIFY 0x50 <pct%> and 0x51 <uint32 LE bytes
//                                                              written> every 4 KB and at the end: the client
//                                                              stays at most a window ahead (flow control)
//                                                           -> NOTIFY 0x52 <uint32 LE offset expected> when a
//                                                              packet does not follow on (one got lost while a
//                                                              flash sector was erased): the client resends
//                                                              from there; later packets are ignored meanwhile
//   3. Client writes CTRL: 0x02                             -> NOTIFY 0x02 (success, reboots) | 0xFF
//   Abort: client writes CTRL 0x03 at any time             -> NOTIFY 0x03
void otaConfirmBeforeUpdate();   // otaVerify.h
void buzzerBluetooth(bool on);   // buzzer.h: its "Bluetooth on" / "off" events
#include <constants.h>

static const uint32_t BLE_OTA_ON_MS = 10UL * 60 * 1000;   // on for 10 min after the start / the last packet
static const uint32_t BLE_OTA_NOWIFI_MS = 60000;          // WiFi down this long: Bluetooth on by itself

#if !OPB_BLUETOOTH
static bool otaInProgress = false;
static bool bleOwnsRadio() { return false; }
static bool bleOtaStart(const char*) { return false; }
static bool bleOtaStop(const char*) { return false; }
static void bleOtaLoop() {}
static uint32_t bleOtaSecondsLeft() { return 0; }
static const char* bleOtaWhy() { return ""; }
static bool bleOtaClient() { return false; }
void updateFreeBluetooth() {}   // nothing to free (constants.h)
#else
#include <NimBLEDevice.h>
#include <esp_bt.h>
#include <esp_ota_ops.h>
#include <WiFi.h>
#include "fwImage.h"   // refuses an image for the other chip

#define OTA_SVC_UUID  "A1B20010-1234-5678-ABCD-EF0123456789"
#define OTA_CTRL_UUID "A1B20011-1234-5678-ABCD-EF0123456789"  // RWN
#define OTA_DATA_UUID "A1B20012-1234-5678-ABCD-EF0123456789"  // W (no response)

static NimBLECharacteristic*  otaCtrl         = nullptr;
static esp_ota_handle_t       otaHandle       = 0;
static const esp_partition_t* otaPartition    = nullptr;
static volatile bool          otaInProgress   = false;
static size_t                 otaBytesWritten = 0;
static size_t                 otaTotalSize    = 0;
static volatile bool          bleClient       = false;     // a client is connected
static volatile uint32_t      bleOffAt        = 0;         // millis(): stop then (unless updating)
static bool                   bleForNoWifi    = false;     // started because WiFi was down
static char                   bleWhy[48]      = "";        // who / what started it
static volatile bool          bleRestartNow   = false;     // update done: restart from the loop
static uint32_t               bleOtaGaps      = 0;         // packets asked again (lost on the way)

static bool bleOwnsRadio() { return bleClient; }
static bool bleOtaClient() { return bleClient; }
static const char* bleOtaWhy() { return bleOtaActive ? bleWhy : ""; }
static uint32_t bleOtaSecondsLeft()
{
    if (!bleOtaActive || bleForNoWifi) return 0;
    int32_t left = (int32_t)(bleOffAt - millis());
    return left > 0 ? (left + 999) / 1000 : 0;
}

static void otaNotify(uint8_t status)
{
    if (!otaCtrl) return;
    otaCtrl->setValue(&status, 1);
    otaCtrl->notify();
}

static bool bleOtaKeyOk(const uint8_t* key, size_t len);   // auth.h: the API key

class OtaCtrlCB : public NimBLECharacteristicCallbacks {
    void onWrite(NimBLECharacteristic* pChar) override {
        NimBLEAttValue v = pChar->getValue();   // a copy: keep it, data() points into it
        size_t len = v.length();
        if (len == 0) return;
        const uint8_t* data = v.data();
        uint8_t cmd = data[0];
        bleOffAt = millis() + BLE_OTA_ON_MS;

        if (cmd == 0x01) {
            uint32_t size = 0;
            if (len >= 5) memcpy(&size, &data[1], 4);
            // the API key follows the size: without it anyone in Bluetooth range could flash
            if (len <= 5 || !bleOtaKeyOk(&data[5], len - 5)) {
                LOGW("ble", "BLE OTA refused: API key missing or wrong (%u bytes after the size)", (unsigned)(len > 5 ? len - 5 : 0));
                otaNotify(0xFF); return;
            }
            otaPartition = esp_ota_get_next_update_partition(nullptr);
            if (!otaPartition || size > otaPartition->size) { otaNotify(0xFF); return; }
            otaConfirmBeforeUpdate();   // a firmware on trial is confirmed first (otaVerify.h)
            // erases nothing yet: each sector right before it is written, so the chip check of the
            // first packet (OtaDataCB) comes before anything is erased
            if (esp_ota_begin(otaPartition, OTA_WITH_SEQUENTIAL_WRITES, &otaHandle) != ESP_OK) {
                otaNotify(0xFF); return;
            }
            otaInProgress   = true;
            otaBytesWritten = 0;
            bleOtaGaps      = 0;
            otaTotalSize    = size;
            LOGI("ble", "BLE OTA update started (%u KB)", (unsigned)(size / 1024));
            updateFeedback(UPD_START, "Bluetooth");
            otaNotify(0x01);
        } else if (cmd == 0x02) {
            if (!otaInProgress) { otaNotify(0xFF); return; }
            otaInProgress = false;
            if (otaTotalSize && otaBytesWritten != otaTotalSize) {
                esp_ota_abort(otaHandle);
                LOGE("ble", "BLE OTA failed: %u of %u bytes received (data lost on the way)", (unsigned)otaBytesWritten, (unsigned)otaTotalSize);
                updateFeedback(UPD_FAILED); otaNotify(0xFF); return;
            }
            if (esp_ota_end(otaHandle) != ESP_OK || esp_ota_set_boot_partition(otaPartition) != ESP_OK) {
                LOGE("ble", "BLE OTA failed: image not accepted");
                updateFeedback(UPD_FAILED); otaNotify(0xFF); return;
            }
            LOGI("ble", "BLE OTA update complete (%u packet(s) asked again)", (unsigned)bleOtaGaps);
            markRestart("firmware update (BLE OTA)");
            otaNotify(0x02);
            bleRestartNow = true;   // the restart from the loop: not inside the NimBLE host task
        } else if (cmd == 0x03) {
            if (otaInProgress) { esp_ota_abort(otaHandle); otaInProgress = false; updateFeedback(UPD_FAILED); LOGW("ble", "BLE OTA aborted by the client"); }
            otaNotify(0x03);
        }
    }
};

class OtaDataCB : public NimBLECharacteristicCallbacks {
    void onWrite(NimBLECharacteristic* pChar) override {
        if (!otaInProgress) return;
        NimBLEAttValue v = pChar->getValue();   // a copy: keep it, data() points into it
        if (v.length() <= 4) return;
        uint32_t off;
        memcpy(&off, v.data(), 4);
        const uint8_t* p = v.data() + 4;
        size_t len = v.length() - 4;
        static uint32_t lastGapAt = 0, lastGapOff = UINT32_MAX;
        if (off != otaBytesWritten) {   // a packet got lost (or a resent one we have): ask for the next one again
            uint32_t now = millis();
            if (off > otaBytesWritten && (otaBytesWritten != lastGapOff || now - lastGapAt > 300)) {
                lastGapOff = otaBytesWritten; lastGapAt = now;
                uint8_t gap[5] = { 0x52 };
                uint32_t want = otaBytesWritten;
                memcpy(&gap[1], &want, 4);
                otaCtrl->setValue(gap, 5);
                otaCtrl->notify();
                bleOtaGaps++;
            }
            return;
        }
        // the chip check (fwImage.h) before the first write: the first packet holds the image header
        if ((otaBytesWritten == 0 && !fwImageOk(p, len)) || esp_ota_write(otaHandle, p, len) != ESP_OK) {
            esp_ota_abort(otaHandle);
            otaInProgress = false;
            LOGE("ble", "BLE OTA failed: wrong image or write error at %u KB", (unsigned)(otaBytesWritten / 1024));
            updateFeedback(UPD_FAILED);
            otaNotify(0xFF);
            return;
        }
        otaBytesWritten += len;
        updateProgress(otaBytesWritten, otaTotalSize);
        bleOffAt = millis() + BLE_OTA_ON_MS;
        static size_t lastNotified = 0;
        if (otaBytesWritten < lastNotified) lastNotified = 0;   // a new update
        if (otaBytesWritten - lastNotified >= 4096 || otaBytesWritten == otaTotalSize) {   // and the last byte
            lastNotified = otaBytesWritten;
            uint8_t msg[2] = { 0x50, (uint8_t)(otaTotalSize ? otaBytesWritten * 100 / otaTotalSize : 0) };
            otaCtrl->setValue(msg, 2);
            otaCtrl->notify();
            uint8_t ack[5] = { 0x51 };
            uint32_t n = otaBytesWritten;
            memcpy(&ack[1], &n, 4);
            otaCtrl->setValue(ack, 5);
            otaCtrl->notify();
        }
    }
};

class BleServerCB : public NimBLEServerCallbacks {
    void onConnect(NimBLEServer*, ble_gap_conn_desc* desc) override {
        bleClient = true;
        // faster: a 7.5 - 15 ms connection interval and long link-layer packets (the client may refuse)
        NimBLEDevice::getServer()->updateConnParams(desc->conn_handle, 6, 12, 0, 400);
        NimBLEDevice::getServer()->setDataLen(desc->conn_handle, 251);
        LOGI("ble", "client connected (handle %u, interval %.1f ms)", desc->conn_handle, desc->conn_itvl * 1.25f);
    }
    void onDisconnect(NimBLEServer*, ble_gap_conn_desc* desc) override {
        bleClient = false;
        if (otaInProgress) { esp_ota_abort(otaHandle); otaInProgress = false; updateFeedback(UPD_FAILED); LOGW("ble", "BLE OTA aborted: client disconnected"); }
        LOGI("ble", "client disconnected (handle %u)", desc->conn_handle);
    }
};

// static: not deleted by NimBLE (setCallbacks(.., false); characteristic callbacks never are)
static OtaCtrlCB   otaCtrlCB;
static OtaDataCB   otaDataCB;
static BleServerCB bleServerCB;

// Start (or keep on for another 10 min); false if this firmware has no Bluetooth any more
// (its memory went to a network update: back after the restart)
static bool bleOtaStart(const char* why)
{
    bleOffAt = millis() + BLE_OTA_ON_MS;
    if (bleOtaActive) return true;
    if (updBtFreed) return false;
    uint32_t before = ESP.getFreeHeap();
    WiFi.setSleep(true);   // WiFi and BLE share the radio: modem sleep is required with both on
    NimBLEDevice::init("OpenPelletBridge");
    NimBLEDevice::setMTU(185);
    NimBLEDevice::setPower(ESP_PWR_LVL_P9);
    NimBLEServer* srv = NimBLEDevice::createServer();
    srv->setCallbacks(&bleServerCB, false);
    NimBLEService* svc = srv->createService(OTA_SVC_UUID);
    otaCtrl = svc->createCharacteristic(OTA_CTRL_UUID, NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::NOTIFY);
    otaCtrl->createDescriptor("2901")->setValue("OTA Control");
    otaCtrl->setCallbacks(&otaCtrlCB);
    NimBLECharacteristic* d = svc->createCharacteristic(OTA_DATA_UUID, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR);
    d->createDescriptor("2901")->setValue("OTA Data");
    d->setCallbacks(&otaDataCB);
    svc->start();
    NimBLEAdvertising* adv = NimBLEDevice::getAdvertising();
    adv->addServiceUUID(OTA_SVC_UUID);
    adv->setScanResponse(true);
    NimBLEDevice::startAdvertising();
    snprintf(bleWhy, sizeof(bleWhy), "%s", why);
    bleForNoWifi = strcmp(why, "no WiFi") == 0;
    bleClient = false;
    bleOtaActive = true;
    buzzerBluetooth(true);
    LOGI("ble", "Bluetooth on for a firmware update (%s), advertising as OpenPelletBridge%s: heap %u -> %u KB free",
         why, bleForNoWifi ? " until WiFi is back" : " for 10 min", (unsigned)(before / 1024), (unsigned)(ESP.getFreeHeap() / 1024));
    return true;
}

// Stop; refused (false) while an update is running
static bool bleOtaStop(const char* why)
{
    if (!bleOtaActive) return true;
    if (otaInProgress) return false;
    bleOtaActive = false;
    bleClient = false;
    otaCtrl = nullptr;
    NimBLEDevice::deinit(true);   // also deletes the server and its characteristics (not our static callbacks)
    WiFi.setSleep(false);
    if (strcmp(why, "network update")) buzzerBluetooth(false);
    LOGI("ble", "Bluetooth off (%s): heap %u KB free", why, (unsigned)(ESP.getFreeHeap() / 1024));
    return true;
}

// From loop(): the restart after an update, the no-WiFi start, the time-outs
static void bleOtaLoop()
{
    if (bleRestartNow) {
        uint32_t ms = updateFeedback(UPD_DONE);
        delay(ms > 1000 ? ms : 1000);   // the client sees 0x02, the success sound plays
        esp_restart();
    }
    static uint32_t wifiDownAt = 0;
    uint32_t now = millis();
    bool wifiUp = WiFi.status() == WL_CONNECTED;
    if (wifiUp) wifiDownAt = 0;
    else if (!wifiDownAt) wifiDownAt = now ? now : 1;
    if (!bleOtaActive) {
        if (!wifiUp && now - wifiDownAt >= BLE_OTA_NOWIFI_MS && !updBtFreed) bleOtaStart("no WiFi");
        return;
    }
    if (otaInProgress || bleClient) return;
    if (bleForNoWifi) { if (wifiUp) bleOtaStop("WiFi is back"); return; }
    if ((int32_t)(now - bleOffAt) >= 0) bleOtaStop("10 min without an update");
}

// Network update (constants.h): stop the BLE stack if it runs and give the controller's memory to
// the heap, so WiFi has receive buffers for the upload. One way: Bluetooth comes back with the restart.
void updateFreeBluetooth()
{
    if (updBtFreed) return;
    uint32_t before = ESP.getFreeHeap();
    if (bleOtaActive) bleOtaStop("network update");
    esp_err_t e = esp_bt_mem_release(ESP_BT_MODE_BTDM);
    updBtFreed = true;
    LOGI("update", "Bluetooth memory released for the update until the restart: heap %u -> %u KB free, largest block %u KB%s",
         (unsigned)(before / 1024), (unsigned)(ESP.getFreeHeap() / 1024),
         (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_8BIT) / 1024), e == ESP_OK ? "" : " (controller memory not released)");
}
#endif   // OPB_BLUETOOTH
