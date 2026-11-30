#pragma once
// HTTP routes for controller settings: /api/bluetooth and /api/telnet.
//
// Split out of main.cpp; included there in the original order (single
// translation unit: the globals live in constants.h).

// GET  /api/bluetooth                  -> { available, active, reason, secondsLeft, client, updating }
// POST /api/bluetooth?active=true|false  Bluetooth on for a firmware update (10 min) / off (bleOta.h)
// Not stored: Bluetooth is off at every start.
// Telnet on / off, stored in NVS and applied at once (switching off ends a session)
void setupTelnet();
void telnetStop();
static void telnetSetEnabled(bool on)
{
    Preferences prefs; prefs.begin("telnet", false); prefs.putBool("enabled", on); prefs.end();
    if (on && !telnetEnabled) { telnetEnabled = true; setupTelnet(); }
    else if (!on && telnetEnabled) { telnetStop(); telnetEnabled = false; LOGI("sys", "telnet stopped"); }
}

void handleRouteBluetooth()
{
    StaticJsonDocument<256> json;
    int code = 200;
    if (wm.server->method() == HTTP_POST) {
        String v = wm.server->arg("active");
        if (!wm.server->hasArg("active")) v = wm.server->arg("enabled");   // the old parameter
        int on = pc::parseOnOff(v.c_str());
        if (on < 0) { json["result"] = "failed - expected active=true/false"; code = 400; }
        else if (on && !OPB_BLUETOOTH) { json["result"] = "failed - this firmware is built without Bluetooth"; code = 409; }
        else if (on && !bleOtaStart(("API " + clientIp()).c_str())) { json["result"] = "failed - Bluetooth is not available until the next restart (its memory went to a network update)"; code = 409; }
        else if (!on && !bleOtaStop(("API " + clientIp()).c_str())) { json["result"] = "failed - a firmware update over Bluetooth is running"; code = 409; }
        else json["result"] = "success";
    }
    else if (wm.server->method() != HTTP_GET) { wm.server->send(405); return; }
    json["available"] = OPB_BLUETOOTH != 0;   // false: built without Bluetooth (-DOPB_BLUETOOTH=0)
    json["active"] = (bool)bleOtaActive;
    if (bleOtaActive) {
        json["reason"] = bleOtaWhy();
        json["secondsLeft"] = bleOtaSecondsLeft();   // 0: until WiFi is back (started without WiFi)
        json["client"] = bleOtaClient();
        json["updating"] = (bool)otaInProgress;
    }
    String out; serializeJson(json, out);
    wm.server->send(code, "application/json; charset=utf-8", out);
}

// GET  /api/telnet                   -> { enabled }
// POST /api/telnet?enabled=true|false  (applied immediately, stored in NVS)
void handleRouteTelnet()
{
    if (wm.server->method() == HTTP_POST)
    {
        String v = wm.server->arg("enabled");
        if (v != "true" && v != "false" && v != "1" && v != "0") {
            wm.server->send(400, "application/json; charset=utf-8", "{\"result\":\"failed - expected enabled=true/false\"}");
            return;
        }
        telnetSetEnabled(v == "true" || v == "1");
    }
    else if (wm.server->method() != HTTP_GET) { wm.server->send(405); return; }
    StaticJsonDocument<96> json;
    if (wm.server->method() == HTTP_POST) json["result"] = "success";
    json["enabled"] = telnetEnabled;
    String out; serializeJson(json, out);
    wm.server->send(200, "application/json; charset=utf-8", out);
}
