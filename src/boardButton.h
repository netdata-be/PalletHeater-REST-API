#pragma once
// The board's button (BOOT / IO0, BOARD_HAS_BUTTON_MENU): several functions on one button,
// with feedback on the LEDs (statusLed.h) and the buzzer (buzzer.h). The DevKit keeps its
// short press and 5 s full reset (main.cpp).
//   1x short      button click; mutes a sounding alarm; clears the red error on LED1
//   2x short      LEDs on / off (setting, kept)
//   3x short      buzzer on / off (setting, kept; a rising / falling tone confirms)
//   4x short      Bluetooth on for a firmware update (10 min) / off again (bleOta.h)
//   5x short      hardware test (statusLed.h): the LEDs run through their colours, every
//                 press plays the next buzzer sound; hold 1 - 3 s to stop it
//   hold 1 s      LED1 white: "held"; released before the countdown: nothing
//   hold 3 s      the full reset counts down: both LEDs amber, faster towards the end, a tick
//                 every second; released before the end: aborted
//   hold 8 s      full reset (WiFi settings and SPIFFS erased, restart)
// The decisions are pc::ButtonDecoder (lib/pelletcore, unit tested).
// The web app has the same button (the BOOT button on the board render): POST /api/button
// action=down / hold / up feeds the decoder like the real one (pressed = real or web).
#include "board.h"

#if BOARD_HAS_BUTTON_MENU

static pc::ButtonDecoder btn;
// The web app's button: down until up, kept down by "hold" every ~0.4 s; without one for 1.5 s it
// is released (a lost connection never holds it down into a full reset)
static volatile bool btnWebDown = false;
static volatile uint32_t btnWebAt = 0;
static const uint32_t BTN_WEB_KEEP_MS = 1500;

static void boardButtonTick()
{
    uint32_t now = millis();
    uint8_t n;
    if (btnWebDown && now - btnWebAt > BTN_WEB_KEEP_MS) { btnWebDown = false; LOGW("sys", "web app button released: no keep-alive for %.1f s", BTN_WEB_KEEP_MS / 1000.0f); }
    bool pressed = resetButton.isPressed() || btnWebDown;
    static bool wasPressed = false;
    static pc::ButtonDecoder::Stage lastStage = pc::ButtonDecoder::IDLE;
    pc::ButtonDecoder::Event ev = btn.update(pressed, now, n);
    // LED feedback while held
    pc::ButtonDecoder::Stage st = btn.stage(now);
    bool testWas = ledTestActive;
    if (testWas) {   // hardware test: every press at once, the decoder's presses do nothing
        if (pressed && !wasPressed) ledTestPress();
        if (lastStage == pc::ButtonDecoder::HELD && st == pc::ButtonDecoder::IDLE) ledTestEnd("button held");
    }
    wasPressed = pressed;
    lastStage = st;
    static int lastSecond = -1;
    if (st == pc::ButtonDecoder::COUNTDOWN) {
        ledResetAt = now + btn.resetInMs(now);
        ledHold = 2;
        int sec = (int)(btn.resetInMs(now) / 1000);
        if (sec != lastSecond) {   // a tick every second of the countdown
            if (lastSecond < 0) LOGW("sys", "button held: full reset in %lu s unless released", (unsigned long)(btn.resetInMs(now) / 1000 + 1));
            lastSecond = sec;
            buzzerPlay(pc::beepPresetIndex("tick"));
        }
    } else {
        ledHold = st == pc::ButtonDecoder::HELD ? 1 : 0;
        lastSecond = -1;
    }
    switch (ev) {
    case pc::ButtonDecoder::PRESSES:
        if (testWas) break;            // the test handled each press itself
        if (n == 1) buttonPressed();   // stoveControl.h
        else if (n == 2) {
            ledCfg.enabled = !ledCfg.enabled;
            ledSaveSettings();
            ledConfirmUntil = now + 400;
            buzzerEvent(BZ_BUTTON);
            LOGI("sys", "button pressed twice: status LEDs %s", ledCfg.enabled ? "on" : "off");
        } else if (n == 3) {
            bool on = buzzerToggle();
            ledConfirmUntil = now + 400;
            LOGI("sys", "button pressed three times: buzzer %s", on ? "on" : "off");
        } else if (n == 4) {
            bool ok = bleOtaActive ? bleOtaStop("button pressed 4 times") : bleOtaStart("button pressed 4 times");
            ledConfirmUntil = now + 400;
            if (!ok) buzzerPlay(pc::beepPresetIndex("falling"));   // on / off: its own sounds (bleOta.h)
            if (!ok) LOGW("sys", "button pressed 4 times: Bluetooth %s", bleOtaActive ? "stays on, an update is running" : "not available until the next restart");
        } else if (n == 5) ledTestBegin("button pressed 5 times");
        else LOGI("sys", "button pressed %u times: no function", n);
        break;
    case pc::ButtonDecoder::ABORTED:
        ledHold = 0;
        buzzerPlay(pc::beepPresetIndex("falling"));
        LOGI("sys", "button released: full reset aborted");
        break;
    case pc::ButtonDecoder::RESET:
        ledHold = 0;
        fullReset();   // stoveControl.h: logs, erases, restarts
        break;
    default: break;
    }
}

// POST /api/button?action=down|hold|up: the button pressed in the web app. Always needs the API
// key: holding it 8 s is a full reset. Answers the stage (idle, down, held, countdown) and with a
// countdown the ms until the reset.
void handleRouteButton()
{
    if (!requestHasValidKey()) { wm.server->send(401, "application/json; charset=utf-8", "{\"error\":\"The button needs the API key (X-API-Key)\"}"); return; }
    String a = wm.server->arg("action");
    uint32_t now = millis();
    if (a == "down" || a == "hold") {
        if (!btnWebDown && a == "down") LOGI("sys", "button pressed in the web app (%s)", clientIp().c_str());
        btnWebDown = true; btnWebAt = now;
    } else if (a == "up") btnWebDown = false;
    else { wm.server->send(400, "application/json; charset=utf-8", "{\"result\":\"failed - action must be down, hold or up\"}"); return; }
    static const char* const STAGE[] = { "idle", "down", "held", "countdown", "done" };
    char out[96];
    snprintf(out, sizeof(out), "{\"result\":\"success\",\"pressed\":%s,\"stage\":\"%s\",\"resetInMs\":%lu}",
             btnWebDown ? "true" : "false", STAGE[btn.stage(now)], (unsigned long)btn.resetInMs(now));
    wm.server->send(200, "application/json; charset=utf-8", out);
}

#endif
