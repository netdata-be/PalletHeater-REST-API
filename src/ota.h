void otaConfirmBeforeUpdate();   // otaVerify.h
#include <ArduinoOTA.h>
#include "constants.h"
#if OPB_BLUETOOTH
#include <NimBLEDevice.h>
#endif
#include <Preferences.h>
#include "constants.h"
#include "fwImage.h"

// The OTA password is the controller's API key (auth.h, NVS; /api/auth shows it),
// not a password in the source code: that one was public in the repository.
void enableOTA(const String& password){
    // same name as the web app (IP settings, default openpelletbridge). ArduinoOTA must not
    // start mDNS itself: it did so with its own name ("Pelletheater"), which replaced
    // openpelletbridge.local on the network. mdnsStart() (setupWifi.h) announces the OTA
    // service (_arduino._tcp) together with the others.
    {
        Preferences p; p.begin("net", true);
        String hn = p.getString("hostname", "openpelletbridge");
        p.end();
        ArduinoOTA.setHostname(hn.c_str());
    }
    ArduinoOTA.setMdnsEnabled(false);
    ArduinoOTA.setPort(3232);
    ArduinoOTA.setPassword(password.c_str());
    ArduinoOTA.onStart([](){
        otaConfirmBeforeUpdate();   // a firmware on trial is confirmed first (otaVerify.h)
        otaActive = true;   // pauses the sensor task: no serial traffic, more time for WiFi
        updateFreeBluetooth();   // stops BLE and gives its memory to WiFi (bleOta.h)
        String type;
        type = (ArduinoOTA.getCommand() == U_FLASH) ? "sketch" : "filesystem";
        LOGI("update", "ArduinoOTA update started");
        updateFeedback(UPD_START, "espota");
    }).onEnd([](){
        LOGI("update", "ArduinoOTA update done");
        markRestart("firmware update (ArduinoOTA)");
        delay(updateFeedback(UPD_DONE));   // ArduinoOTA restarts right after this; the LEDs stay green
        otaActive = false;
    }).onProgress([](unsigned int progress, unsigned int total){
        esp_task_wdt_reset();
        updateProgress(progress, total);
        // wrong chip (fwImage.h), chunks <= 1460 bytes: the abort ends ArduinoOTA's receive
        // loop, Update.end() fails -> onError, espota reports the failure
        fwUpdateChipOk(progress);
    }).onError([](ota_error_t error){
        if (otaActive) { updateFeedback(UPD_FAILED); updateFailedRestart(); }   // Bluetooth freed: restart
        otaActive = false;
        LOGE("update", "ArduinoOTA error %u", error);
        switch(error){
            case OTA_AUTH_ERROR:
                LOGE("update", "ArduinoOTA: Auth failed");
                break;
            case OTA_BEGIN_ERROR:
                LOGE("update", "ArduinoOTA: Begin failed");
                break;
            case OTA_CONNECT_ERROR:
                LOGE("update", "ArduinoOTA: Connect failed");
                break;
            case OTA_RECEIVE_ERROR:
                LOGE("update", "ArduinoOTA: Receive failed");
                break;
            case OTA_END_ERROR:
                LOGE("update", "ArduinoOTA: End failed");
                break;
            default:
                LOGE("update", "ArduinoOTA: unknown error");
        }
    });

    ArduinoOTA.begin();
}