#pragma once
// Writing settings to the stove (energy saving, fan, flame, errors, display) and
// the combustion / pellet quality settings (/cq, /display, /api/burn).
//
// Split out of main.cpp; included there in the original order (single
// translation unit: the globals live in constants.h).

void fullReset()
{
    onboardLED.off();
    onboardLED.flash(20, 50, 50, 50, 50);
    LOGW("sys", "full reset (reset button held 5 s): erasing WiFi settings and SPIFFS");
    wm.resetSettings();
    SPIFFS.format();
    onboardLED.flash();
    restartWith("full reset (reset button)");
}

void buttonPressed()
{
    led.toggle();
    LOGI("sys", "reset button pressed");
    buzzerButton();   // click, or mutes a sounding error (buzzer.h)
}

// A whole number from a request argument: digits only (no "12abc", no "-1", no empty value)
static bool argUInt(const String& arg, int& out)
{
    String a = arg; a.trim();
    if (!a.length() || a.length() > 5) return false;
    for (unsigned int i = 0; i < a.length(); i++) if (!isDigit(a[i])) return false;
    out = a.toInt();
    return true;
}

bool setDisplay(int menu)
{
    return stove.write(ram, displayMenuAddr, menu);
}

bool setEnergySavingStart(int start)
{
    if ((start >= 0) && (start <= 3))
    {
        if (stove.write(eeprom, energySavingStartAddr, start) ) {
            delay(20); // delay to ensure the stove has time to process the first write before we read back the value
            return true;
        } else {
            return false;
        }
    }
    else
    {
        LOGW("stove", "start not in range, it should be between 0 and 3");
        return false;
    }
}

bool setEnergySavingStop(int stop)
{
    if ((stop >= 0) && (stop <= 3))
    {
        if (stove.write(eeprom, energySavingStopAddr, stop) ) {
            delay(20); // delay to ensure the stove has time to process the first write before we read back the value
            return true;
        } else {
            return false;
        }
    }
    else
    {
        LOGW("stove", "stop not in range, it should be between 0 and 3");
        return false;
    }
}

bool setRoomFanSpeed(int speed)
{
    if ((speed >= 0) && (speed <= 3))
    {
        if (stove.write(eeprom, roomFanEepromAddr, speed) ) {
            delay(20);
            return stove.write(ram, roomFanAddr, speed);
        } else {
            return false;
        }
    }
    else
    {
        LOGW("stove", "speed not in range, it should be between 0-3");
        return false;
    }
}

bool setCombustionQuality(int raw)
{
    if (!pc::combustionQualityLabel(raw)) return false;   // 2 - 8 or 76 (+G) only
    if (!stove.write(eeprom, combustionQualityAddr, raw)) return false;
    cachedCombustionQuality = raw;
    return true;
}

int readErrorMemory(int pos)
{
    switch (pos)
    {
    case 0 ... 4:
        pos = errorMemoryBaseAddr + pos;
        return stove.read(eeprom, byte(pos));
        break;
    }
    return -1;
}

int getErrorMemory(int pos)
{
    int error = -1;
    switch (pos)
    {
    case 0 ... 4:
        pos = errorMemoryBaseAddr + pos;
        error = stove.read(eeprom, byte(pos));
        break;
    }
    return error;
}

bool setFlamePower(int power)
{
    if ((power >= 1) && (power <= 4))
    {
        return stove.write(eeprom, flamePowerEepromAddr, power);
    }
    else
    {
        LOGW("stove", "flame power %d not in range, it should be between 1 and 4", power);
        return false;
    }
}

bool setError(int pos, int error)
{
    if (pos < 0 || pos > 4 || error < 0 || error > 255) return false;
    return stove.write(eeprom, errorMemoryBaseAddr + pos, error);
}

// Legacy /cq?s=<raw>: the raw combustion quality (2 - 8, 76 = +G); POST /api/burn takes the labels.
// Checked like /api/burn: an unknown value is refused, a failed write is reported.
void handleRouteCQ()
{
    StaticJsonDocument<200> json;
    int code = 200, v = -1;
    const char* result = "success";
    if (!wm.server->hasArg("s")) { code = 400; result = "failed - s is required: the raw combustion quality 2 - 8 (-3 .. +3) or 76 (+G)"; }
    else if (!argUInt(wm.server->arg("s"), v) || !pc::combustionQualityLabel(v)) { code = 400; result = "failed - s must be 2 - 8 (-3 .. +3) or 76 (+G)"; }
    else if (!setCombustionQuality(v)) { code = 500; result = "failed - RS232 error"; }
    json["action"] = code == 200 ? "ok" : "failed";
    json["result"] = result;
    if (code == 200) json["combustionQuality"] = pc::combustionQualityLabel(v);
    sendJson(code, json);
}

const char* getRemoteMenuName(int id);   // registers.h (included later)

// Legacy /display?menu=<id>: show a menu on the remote (RAM 0x1A); only menu ids known in registers.h
void handleRouteDisplay()
{
    StaticJsonDocument<200> json;
    int code = 200, v = -1;
    const char* result = "success";
    if (!wm.server->hasArg("menu")) { code = 400; result = "failed - menu is required (a menu id, see /api/remote menuId)"; }
    else if (!argUInt(wm.server->arg("menu"), v) || v > 255 || getRemoteMenuName(v)[0] == '(') { code = 400; result = "failed - menu must be a known menu id (0 = main screen)"; }
    else if (!setDisplay(v)) { code = 500; result = "failed - RS232 error"; }
    json["action"] = code == 200 ? "ok" : "failed";
    json["result"] = result;
    if (code == 200) json["menu"] = getRemoteMenuName(v);
    sendJson(code, json);
}

const char* getCombustionQualityLabel(int val) { return pc::combustionQualityLabel(val); }
const char* getPelletQualityLabel(int val) { return pc::pelletQualityLabel(val); }
int combustionQualityFromLabel(const String& rawLabel) { return pc::combustionQualityFromLabel(rawLabel.c_str()); }
int pelletQualityFromLabel(const String& rawLabel) { return pc::pelletQualityFromLabel(rawLabel.c_str()); }

void handleRouteBurn()
{
    StaticJsonDocument<200> json;
    int http_code = 200;
    json.clear();

    if (wm.server->method() == HTTP_POST)
    {
        for (uint8_t i = 0; i < wm.server->args(); i++)
        {
            if (wm.server->argName(i) == "combustionQuality")
            {
                int val = combustionQualityFromLabel(wm.server->arg(i));
                if (val != -1)
                {
                    if (stove.write(eeprom, combustionQualityAddr, val))
                    {
                        cachedCombustionQuality = val;
                        json["result"] = "success";
                    }
                    else
                    {
                        json["result"] = "failed - RS232 error";
                        http_code = 500;
                    }
                }
                else
                {
                    json["result"] = "failed - combustionQuality must be one of: +G, -3, -2, -1, 0, +1, +2, +3";
                    http_code = 400;
                }
            }
            if (wm.server->argName(i) == "pelletQuality")
            {
                int val = pelletQualityFromLabel(wm.server->arg(i));
                if (val != -1)
                {
                    if (stove.write(eeprom, pelletQualityAddr, val))
                    {
                        cachedPelletQuality = val;
                        json["result"] = "success";
                    }
                    else
                    {
                        json["result"] = "failed - RS232 error";
                        http_code = 500;
                    }
                }
                else
                {
                    json["result"] = "failed - pelletQuality must be one of: -5, -4, -3, -2, -1, 0, +1, +2, +3, +4, +5";
                    http_code = 400;
                }
            }
        }
    }
    else if (wm.server->method() != HTTP_GET)
    {
        wm.server->send(405);
        return;
    }

    int cq = (wm.server->method() == HTTP_GET) ? stove.read(eeprom, combustionQualityAddr) : cachedCombustionQuality;
    const char* cqLabel = getCombustionQualityLabel(cq);
    json["combustionQuality"] = cqLabel ? cqLabel : "Unknown";

    int pq = (wm.server->method() == HTTP_GET) ? stove.read(eeprom, pelletQualityAddr) : cachedPelletQuality;
    const char* pqLabel = getPelletQualityLabel(pq);
    json["pelletQuality"] = pqLabel ? pqLabel : "Unknown";

    sendJson(http_code, json);
}
