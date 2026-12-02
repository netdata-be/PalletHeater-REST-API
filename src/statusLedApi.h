#pragma once
// WS2812 status LEDs (statusLed.h): the states of LED1 / LED2 from WiFi and the stove, and
// GET/POST /api/leds. Only on boards with them (BOARD_HAS_WS2812); included after the stove
// cache, the pellet and the update modules (single translation unit).
#if BOARD_HAS_WS2812

// LED2 from the cached stove values (stoveCache.h); no bus access
static uint8_t ledStoveState(bool& warn)
{
    warn = false;
    if (stove.linkDown || (lastFastStatesAt && stoveState == UNKNOWN)) return LS_LINK_DOWN;
    if (!lastFastStatesAt) return LS_OFF;   // nothing read yet
    if (stoveState >= ALARM || confirmedCurrentError || pelletsEmptyOff()) return LS_ALARM;
    // warnings, as in GET /api/state: pellet reserve running, an error the stove counts down
    // (pendingError, e.g. E1 hopper lid open), the remote's sensor not used
    warn = (pc::reserveSensorLow(cachedPelletSensor) && !pc::reserveRefilling(cachedPelletSensor)) || cachedLowPallet
        || cachedCurrentError > 0 || remoteSensorNotUsed();
    switch (stoveState) {
    case STARTING: case PALLET_LOADING: case IGNITION: return LS_STARTING;
    case WORKING:          return LS_WORKING;
    case BRAZIER_CLEANING: return LS_CLEANING;
    case FINAL_CLEANING:   return LS_EXTINGUISHING;
    case STANDBY:          return LS_STANDBY;
    default:               return LS_OFF;
    }
}
static bool ledNightNow()
{
    if (!ledCfg.night || ledCfg.nightFrom == ledCfg.nightTo) return false;
    time_t t = time(nullptr);
    if (t <= 1700000000) return false;   // clock not set: no night
    struct tm lt;
    localtime_r(&t, &lt);
    int h = lt.tm_hour, f = ledCfg.nightFrom, e = ledCfg.nightTo;
    return f < e ? h >= f && h < e : h >= f || h < e;
}

// Hardware test (statusLed.h: ledTestDraw): start, stop, a button press (boardButton.h)
static int8_t ledTestSound = -1;   // index of the buzzer preset the last press played
static void ledTestBegin(const char* who)
{
    uint32_t now = millis();
    ledTestStart = now;
    ledTestUntil = now + LED_TEST_MS;
    ledTestSound = -1;
    ledTestActive = true;
    buzzerPlay(pc::beepPresetIndex("chime"));
    LOGI("sys", "hardware test started (%s): LED1 rainbow, LED2 rainbow, red / green / blue / white, both; "
         "every button press plays the next buzzer sound; ends 5 min after the last press", who);
}
static void ledTestEnd(const char* why)
{
    if (!ledTestActive) return;
    ledTestActive = false;
    buzzerPlay(pc::beepPresetIndex("falling"));
    LOGI("sys", "hardware test stopped (%s)", why);
}
static void ledTestPress()
{
    int n;
    const pc::BeepPreset* p = pc::beepPresets(n);
    ledTestSound = (ledTestSound + 1) % n;
    buzzerPlay(ledTestSound);
    uint32_t now = millis();
    ledTestPressUntil = now + 120;
    ledTestUntil = now + LED_TEST_MS;
    LOGI("sys", "hardware test: button pressed, buzzer '%s' (%d of %d)", p[ledTestSound].name, ledTestSound + 1, n);
}

// From loop() (statusLedLoop), every 200 ms
void ledsStateTick()
{
    static uint32_t last = 0;
    static bool first = true;
    if (millis() - last < 200) return;
    last = millis();
    if (ledTestActive && !ledBefore(last, ledTestUntil)) ledTestEnd("5 min without a button press");
    if (first) {   // a crash, watchdog, brown-out or rolled back update before this start
        first = false;
        ledError = resetIsCrash(esp_reset_reason()) || otaRolledBack.length();
    }
    if (WiFi.status() == WL_CONNECTED) ledSys = LS_CONNECTED;
    else ledSys = wm.getConfigPortalActive() ? LS_PORTAL : LS_CONNECTING;
    ledBleUpdate = otaInProgress;   // bleOta.h
    bool warn;
    ledStove = ledStoveState(warn);
    ledStoveWarn = warn;
    ledNight = ledNightNow();
}

// New LED settings (web app, telnet): applied at once, stored in NVS
static void ledApply(const LedSettings& c, const char* who)
{
    ledCfg = c;
    ledSaveSettings();
    ledNight = ledNightNow();
    LOGI("sys", "status LEDs: %s, brightness %u %%, night off %s (%02u - %02u h) (%s)", c.enabled ? "on" : "off",
         c.brightness, c.night ? "on" : "off", c.nightFrom, c.nightTo, who);
}

// GET/POST /api/leds: enabled, brightness 1 - 100 (% of the driver's cap), night (off from
// nightFrom to nightTo, local hours), test=true|false (hardware test, not stored); GET also
// shows what the LEDs show now
void handleRouteLeds()
{
    DynamicJsonDocument json(wm.server->hasArg("looks") ? 3072 : 768);
    int code = 200;
    if (wm.server->method() == HTTP_POST && wm.server->hasArg("test")) {   // on its own: no settings
        int b = pc::parseOnOff(wm.server->arg("test").c_str());
        if (b < 0) { json["result"] = "failed - test must be true / false"; code = 400; }
        else {
            if (b) ledTestBegin(("API " + clientIp()).c_str());
            else ledTestEnd(("API " + clientIp()).c_str());
            json["result"] = "success";
        }
    } else if (wm.server->method() == HTTP_POST) {
        auto has = [](const char* k) { return wm.server->hasArg(k); };
        auto arg = [](const char* k) { String v = wm.server->arg(k); v.trim(); return v; };
        LedSettings c = ledCfg;
        String err;
        int v, b;
        if (has("enabled")) { if ((b = pc::parseOnOff(arg("enabled").c_str())) < 0) err = "enabled must be true / false"; else c.enabled = b == 1; }
        if (has("brightness")) { if (!pc::parseIntRange(arg("brightness").c_str(), 1, 100, v)) err = "brightness must be 1 - 100"; else c.brightness = v; }
        if (has("night")) { if ((b = pc::parseOnOff(arg("night").c_str())) < 0) err = "night must be true / false"; else c.night = b == 1; }
        if (has("nightFrom")) { if (!pc::parseIntRange(arg("nightFrom").c_str(), 0, 23, v)) err = "nightFrom must be 0 - 23"; else c.nightFrom = v; }
        if (has("nightTo")) { if (!pc::parseIntRange(arg("nightTo").c_str(), 0, 23, v)) err = "nightTo must be 0 - 23"; else c.nightTo = v; }
        if (err.length()) { json["result"] = "failed - " + err; code = 400; }
        else {
            ledApply(c, clientIp().c_str());
            json["result"] = "success";
        }
    } else if (wm.server->method() != HTTP_GET) { wm.server->send(405); return; }
    json["enabled"] = ledCfg.enabled;
    json["brightness"] = ledCfg.brightness;
    json["maxPwmPercent"] = LED_MAX_PWM * 100 / 255;
    json["night"] = ledCfg.night;
    json["nightFrom"] = ledCfg.nightFrom;
    json["nightTo"] = ledCfg.nightTo;
    json["nightActive"] = (bool)ledNight;
    json["sys"] = LED_LOOK[ledSysState()].name;
    json["stove"] = LED_LOOK[ledStove].name;
    json["stoveWarning"] = (bool)ledStoveWarn;
    // For the LED mirror in the web app: the controller's clock (the 2 s patterns run on it), what
    // overrides the states, and with ?looks=1 the colour table itself (statusLed.h: LED_LOOK)
    uint32_t nowMs = millis();
    json["ms"] = nowMs;
    // the button's own feedback (boardButton.h): 1 = held (LED1 white), 2 = full reset counting down
    // (both amber, faster towards the end); confirmMs: LED1 white after 2x / 3x / 4x
    json["hold"] = ledHold;
    if (ledHold == 2) json["resetInMs"] = (int32_t)(ledResetAt - nowMs) > 0 ? ledResetAt - nowMs : 0;
    if (ledBefore(nowMs, ledConfirmUntil)) json["confirmMs"] = ledConfirmUntil - nowMs;
    if (ledBefore(nowMs, ledButtonUntil)) json["buttonMs"] = ledButtonUntil - nowMs;
    if (updPhase != UPH_NONE || ledSysState() == LS_UPDATE) {
        JsonObject u = json.createNestedObject("update");
        u["phase"] = updPhase == UPH_WRITE ? "writing" : updPhase == UPH_DONE ? "done" : updPhase == UPH_FAILED ? "failed" : "waiting";
        u["done"] = (uint32_t)updDone;
        u["total"] = (uint32_t)updTotal;
        u["dataAgeMs"] = nowMs - updDataAt;
        u["phaseAgeMs"] = nowMs - updPhaseAt;
        u["chunk"] = ledBleUpdate ? LED_UPD_CHUNK_BLE : LED_UPD_CHUNK;
    }
    if (wm.server->hasArg("looks")) {
        JsonArray a = json.createNestedArray("looks");
        for (int i = 0; i < LS_COUNT; i++) {
            const LedLook& l = LED_LOOK[i];
            JsonObject o = a.createNestedObject();
            o["name"] = l.name;
            JsonArray c = o.createNestedArray("rgb"); c.add(l.r); c.add(l.g); c.add(l.b);
            o["pattern"] = l.pattern;   // 16 steps of 125 ms, bit 15 first
            if (l.ar | l.ag | l.ab) { JsonArray x = o.createNestedArray("alt"); x.add(l.ar); x.add(l.ag); x.add(l.ab); }
        }
    }
    JsonObject t = json.createNestedObject("test");
    t["running"] = (bool)ledTestActive;
    if (ledTestActive) {
        uint32_t now = millis();
        t["phase"] = ledTestPhase(now);
        t["secondsLeft"] = ledBefore(now, ledTestUntil) ? (ledTestUntil - now + 999) / 1000 : 0;
        int n;
        const pc::BeepPreset* p = pc::beepPresets(n);
        t["elapsedMs"] = nowMs - ledTestStart;
        t["pressMs"] = ledBefore(nowMs, ledTestPressUntil) ? ledTestPressUntil - nowMs : 0;
        if (ledTestSound >= 0) t["lastSound"] = p[ledTestSound].name;
        else t["lastSound"] = nullptr;
        t["soundsTotal"] = n;
    }
    String out; serializeJson(json, out);
    wm.server->send(code, "application/json; charset=utf-8", out);
}

#endif
