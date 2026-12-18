#pragma once
// HTTP routes: room fan, error memory, health, flame power, power on/off and the
// legacy single register read (/set).
//
// Split out of main.cpp; included there in the original order (single
// translation unit: the globals live in constants.h).

void handleRouteFanspeed()
{
    StaticJsonDocument<350> json;
    int http_code;
    http_code=200;
    json.clear();

    if (wm.server->method() == HTTP_POST)
    {
        for (uint8_t i = 0; i < wm.server->args(); i++)
        {
            if (wm.server->argName(i) == "speed")
            {
                if (  wm.server->arg(i) == "0" ||  wm.server->arg(i) == "1" ||  wm.server->arg(i) == "2" ||  wm.server->arg(i) == "3") 
                {
                    int speed = wm.server->arg(i).toInt();
                    if ( setRoomFanSpeed(speed) )
                    {
                        json["result"] = "success";
                    } else 
                    {
                        json["result"] = "Failed - RS2232 error...";
                        http_code=500;
                    }
                } else
                {
                    json["result"] = "failed - Speed is out of range: Should be between 0 and 3";
                    http_code=400;
                }
            }
        }
    }
    
    if (wm.server->method() == HTTP_GET || wm.server->method() == HTTP_POST)
    {
        getRoomFanSpeed();
        json["speed"] = roomFanSpeed;
    } else {
        wm.server->send(405);
        return;
    }

    sendJson(http_code, json);
}

static bool isKnownErrorId(const String& arg, int& out)
{
    String a = arg; a.trim();
    if (a.length() == 0) return false;
    for (unsigned int i = 0; i < a.length(); i++) if (!isDigit(a[i])) return false;
    int v = a.toInt();
    if (!pc::errorInfo(v)) return false;   // only values from the error table (lib/pelletcore)
    out = v;
    return true;
}

void handleRouteErrors()
{
    StaticJsonDocument<450> json;
    json.clear();
    bool failed = false;   // a write the stove did not confirm

    if (wm.server->method() == HTTP_POST)
    {
        // Validate every MemoryPos_N argument before writing anything
        for (uint8_t i = 0; i < wm.server->args(); i++)
        {
            if (!wm.server->argName(i).startsWith("MemoryPos_")) continue;
            int dummy;
            if (!isKnownErrorId(wm.server->arg(i), dummy))
            {
                StaticJsonDocument<192> err;
                err["result"] = "failed - " + wm.server->argName(i) + " must be a known error id (see /api docs), e.g. 0 to clear";
                sendJson(400, err);
                return;
            }
        }
        for (uint8_t i = 0; i < wm.server->args(); i++)
        {
            String k = wm.server->argName(i);
            if (k.length() != 11 || !k.startsWith("MemoryPos_") || k[10] < '1' || k[10] > '5') continue;
            int error = 0, pos = k[10] - '1';
            isKnownErrorId(wm.server->arg(i), error);
            if (setError(pos, error)) { cachedErrors[pos] = error; json["action"] = k + " set"; }
            else { json["action"] = k + " failed - RS232 error"; failed = true; }
        }
    }

    if (wm.server->method() == HTTP_GET || wm.server->method() == HTTP_POST)
    {
        const char* memKeys[5] = {"MemoryPos_1","MemoryPos_2","MemoryPos_3","MemoryPos_4","MemoryPos_5"};
        int errors[5];
        bool hasErrors = false;
        for (int i = 0; i < 5; i++) {
            errors[i] = getErrorMemory(i);
            if (errors[i] >= 0) cachedErrors[i] = errors[i];
            if (errors[i] != 0) hasErrors = true;
        }
        if (!hasErrors) {
            json["previousErrors"] = false;
        } else {
            JsonObject obj_errors = json.createNestedObject("previousErrors");
            for (int i = 0; i < 5; i++) {
                if (errors[i] != 0) {
                    JsonObject eb = obj_errors.createNestedObject(memKeys[i]);
                    eb["id"]    = errors[i];
                    eb["error"] = getErrorCode(errors[i]);
                    eb["desc"]  = getErrorDesc(errors[i]);
                }
            }
        }
    } else
    {
        wm.server->send(405);
        return;
    }

    sendJson(failed ? 500 : 200, json);
}

// Legacy /error?0=<id>&1=<id>...: error memory position 0 - 4, checked like POST /api/errors
// (every value first, nothing is written when one is wrong)
void handleRouteSetError()
{
    StaticJsonDocument<200> json;
    int vals[5] = { -1, -1, -1, -1, -1 }, n = 0;
    for (uint8_t i = 0; i < wm.server->args(); i++) {
        String k = wm.server->argName(i);
        if (k.length() != 1 || k[0] < '0' || k[0] > '4') continue;
        if (!isKnownErrorId(wm.server->arg(i), vals[k[0] - '0'])) {
            json["action"] = "failed";
            json["result"] = "failed - " + k + " must be a known error id (see /api docs), e.g. 0 to clear";
            sendJson(400, json);
            return;
        }
        n++;
    }
    if (!n) { json["action"] = "failed"; json["result"] = "failed - give at least one position: 0 - 4 = error id"; sendJson(400, json); return; }
    bool ok = true;
    for (int p = 0; p < 5; p++) if (vals[p] >= 0) { if (setError(p, vals[p])) cachedErrors[p] = vals[p]; else ok = false; }
    json["action"] = ok ? "ok" : "failed";
    json["result"] = ok ? "success" : "failed - RS232 error";
    sendJson(ok ? 200 : 500, json);
}

void handleRouteHealth()
{
    StaticJsonDocument<350> json;
    json.clear();
    int http_code;
    if (wm.server->method() == HTTP_GET)
    {
        // stove.read() returns -1 on a serial error; 0 is a valid value.
        if (stove.read(ram, ambTempAddr) >= 0)
        {
            json["health"] = "Healthy";
            http_code=200;

        } else 
        {
            json["health"] = "Failed to talk to Stove";
            http_code=500;
        }
    } else {
        wm.server->send(405);
        return;
    }

    sendJson(http_code, json);
}

void handleRouteFlamePower()
{
    StaticJsonDocument<350> json;
    int http_code;
    http_code=200;
    json.clear();


    if (wm.server->method() == HTTP_POST)
    {
        for (uint8_t i = 0; i < wm.server->args(); i++)
        {
            if (wm.server->argName(i) == "power")
            {
                if (  wm.server->arg(i) == "1" ||  wm.server->arg(i) == "2" ||  wm.server->arg(i) == "3" ||  wm.server->arg(i) == "4") 
                {
                    int power = wm.server->arg(i).toInt();
                    if (setFlamePower(power))
                    {
                        json["result"] = "success";
                        http_code=200;
                    } else
                    {
                        json["result"] = "Failed - RS2232 error...";
                        http_code=500;
                    }
                } else
                {
                    json["result"] = "failed - power is out of range: Should be between 1 and 4";
                    http_code=400;
                }
            }
        }
    }
    
    if (wm.server->method() == HTTP_GET || wm.server->method() == HTTP_POST)
    {
        getFlamePower();
        json["power"] = flamePower;
    } else
    {
        wm.server->send(405);
        return;
    }

    sendJson(http_code, json);
}

// Core power helpers — return the result message and set http_code by reference.
// Caller must have called getStoveState() beforehand.

String doStoveOff(int &http_code)
{
    http_code = 200;
    switch (stoveState)
    {
    case OFF:
    case ALARM_STATE:
    case IGNITION_FAILURE:
        http_code = 202;
        return "Stove already off";
    case STARTING:
    case PALLET_LOADING:
        if (stove.write(ram, stoveStateAddr, 0)) return "Powered off sent - 0";
        http_code = 500;
        return "FAILED to send Power off - 0";
    case ALARM:
        // nothing written in an alarm: a shutdown could reset the alarm (how the stove reacts
        // is not known); clear it on the stove. Also an off from Loxone (its switch goes to Off
        // at an alarm) writes nothing here.
        http_code = 202;
        return "Stove in alarm - nothing sent (clear the alarm on the stove)";
    // standby (energy saving: no flame, the fume fan may still cool down) and brazier cleaning
    // (burning): the stove's own shut-down (6, final cleaning), as from working - not 0, which
    // could stop the fume fan while the stove is still hot
    case IGNITION:
    case WORKING:
    case BRAZIER_CLEANING:
    case STANDBY:
        if (stove.write(ram, stoveStateAddr, 6)) return "Powered off sent - 6";
        http_code = 500;
        return "FAILED to send Power off - 6";
    case FINAL_CLEANING:
        http_code = 202;
        return "Stove already shutting down - Final cleaning";
    default:
        http_code = 500;
        return "Unknown state [RS232 Serial Error]";
    }
}

String doStoveOn(int &http_code)
{
    http_code = 200;
    if (pelletsEmptyOff())
    {
        http_code = 409;
        LOGW("stove", "switch on refused (%s): pellets used up, refill the hopper first", cmdSource[0] ? cmdSource : clientIp().c_str());
        return "Refused: pellets used up (the stove switched itself off at the end of the pellet reserve) - refill the hopper first";
    }
    switch (stoveState)
    {
    // off, also after an error (8, 9, 10): the stove starts normally; the error it still reports is
    // history from then on (pc::StaleError, stoveCache.h)
    case OFF:
    case ALARM:
    case IGNITION_FAILURE:
    case ALARM_STATE:
        if (stove.write(ram, stoveStateAddr, 1)) return stoveState == OFF ? "Powered on sent" : "Powered on sent (after an error)";
        http_code = 500;
        return "FAILED to send Power on";
    case FINAL_CLEANING:
        http_code = 409;
        return "Refused: the stove is still shutting down (final cleaning) - switch it on once it is off";
    case UNKNOWN:
        http_code = 503;
        return "No answer from the stove (serial link down)";
    default:   // starting, pellet loading, ignition, working, brazier cleaning, standby
        http_code = 202;
        return "Stove already on";
    }
}

void loxonePowerCmd(bool on, int httpCode);   // loxone.h
void handleRoutePower()
{
    StaticJsonDocument<350> json;
    json.clear();
    int http_code = 200;

    if (wm.server->method() != HTTP_GET && wm.server->method() != HTTP_POST)
    {
        wm.server->send(405);
        return;
    }

    getStoveState();

    if (wm.server->method() == HTTP_POST)
    {
        for (uint8_t i = 0; i < wm.server->args(); i++)
        {
            if (wm.server->argName(i) == "state")
            {
                String message;
                if (wm.server->arg(i) == "off")
                {
                    message = doStoveOff(http_code);
                    loxonePowerCmd(false, http_code);   // from Loxone: not pushed back (loxone.h)
                }
                else if (wm.server->arg(i) == "on")
                {
                    message = doStoveOn(http_code);
                    loxonePowerCmd(true, http_code);    // refused (409) / failed: the real state is pushed
                }
                else
                {
                    message = "Unknown state argument";
                    http_code = 400;
                }
                json["result"] = message;
            }
        }
    }
    getStoveState();
    json["stoveState"] = stoveState;
    json["state"] = StoveStateStr;
    json["poweredOn"] = StoveIsOn;

    sendJson(http_code, json);
}

void setStoveOn()
{
    int http_code = 200;
    StaticJsonDocument<250> json;
    json.clear();
    getStoveState();

    json["result"] = doStoveOn(http_code);

    getStoveState();
    JsonObject obj_stove = json.createNestedObject("stoveState");
    obj_stove["stoveState"] = stoveState;
    obj_stove["state"] = StoveStateStr;
    obj_stove["poweredOn"] = StoveIsOn;

    sendJson(http_code, json);
}

void setStoveOff()
{
    int http_code = 200;
    StaticJsonDocument<250> json;
    json.clear();
    getStoveState();

    json["result"] = doStoveOff(http_code);

    getStoveState();
    JsonObject obj_stove = json.createNestedObject("stoveState");
    obj_stove["stoveState"] = stoveState;
    obj_stove["state"] = StoveStateStr;
    obj_stove["poweredOn"] = StoveIsOn;

    sendJson(http_code, json);
}

void getParams()
{
    // GET /set?type=ram|eeprom&int=<addr>  (legacy) — read a single register.
    // Also accepts address=<addr> in decimal or hex (0x..), like /api/dump.
    StaticJsonDocument<384> json;
    byte type = ram;
    String t = wm.server->arg("type");
    t.toLowerCase();
    if (t == "eeprom") type = eeprom;
    else if (t.length() && t != "ram") {
        wm.server->send(400, "application/json; charset=utf-8", "{\"error\":\"type must be ram or eeprom\"}");
        return;
    }

    String a = wm.server->hasArg("int") ? wm.server->arg("int") : wm.server->arg("address");
    a.trim();
    char* endp = nullptr;
    long addr = (a.startsWith("0x") || a.startsWith("0X")) ? strtol(a.c_str() + 2, &endp, 16) : strtol(a.c_str(), &endp, 10);
    if (a.length() == 0 || (endp && *endp != '\0') || addr < 0 || addr > 255) {
        wm.server->send(400, "application/json; charset=utf-8", "{\"error\":\"int (or address) must be 0-255, decimal or 0x hex\"}");
        return;
    }

    char key[8];
    snprintf(key, sizeof(key), "0x%02X", type);
    JsonObject typeObj = json.createNestedObject(key);
    snprintf(key, sizeof(key), "0x%02X", (unsigned)addr);
    JsonObject address = typeObj.createNestedObject(key);

    int value = stove.read(type, (byte)addr);
    address["Address_int"] = (int)addr;
    if (value < 0) {
        address["error"] = "Failed to get value RS232 error";
        String out; serializeJson(json, out);
        wm.server->send(500, "application/json; charset=utf-8", out);
        return;
    }
    address["Value_int"] = value;
    // Decoded text (same as /api/dump); previously this was the raw byte as a
    // character, which produced invalid JSON for values below 0x20.
    address["Value_txt"] = (type == eeprom) ? getEepromValueTxt((byte)addr, value) : getRamValueTxt((byte)addr, value);
    snprintf(key, sizeof(key), "0x%02X", value);
    address["Value_hex"] = key;

    String out; serializeJson(json, out);
    wm.server->send(200, "application/json; charset=utf-8", out);
}
