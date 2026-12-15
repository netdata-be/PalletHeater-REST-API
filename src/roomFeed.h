#pragma once
// External room temperature (Loxone) in place of the remote control.
//
// When the remote control is not heard, the stove regulates on its own sensor, which sits in the
// stove and reads too warm. With this feed on, a room temperature from Loxone is handed to the
// stove. Two ways: the controller asks a control of the Miniserver every minute itself
// (roomTempInput, GET /jdev/sps/io/<input>/state in loxone.h), or Loxone / any client sends it
// (POST /api/roomtemp?value=21.5). It is handed to the stove as if the remote control sent it: RAM 0x8F
// (the remote's temperature) and the contact countdowns RAM 0x2E / 0x6B, which the stove needs
// above 0 before it uses 0x8F (pc::RoomFeed, verified 14/12/2026). RAM only: nothing in EEPROM.
//
//   - only while the remote control is not heard; it stops as soon as the remote shows up again
//   - no value for 3 minutes (asked by the controller) / 20 minutes (sent by Loxone: a virtual
//     output only sends at a change), or switched off: the countdowns are set to 0 and the stove goes back
//     to its own sensor at once
//   - a restart without power loss (update, crash) does not interrupt it: RTC memory remembers that it
//     fed and the value, and with that value still in 0x8F the running countdowns are taken over
//   - the switch is in the Loxone settings (roomTemp, NVS "loxone"), loxone.h sets roomFeedEnabled
//
// The sensor task does the bus work (gRoomFeed, group "room feed" in stoveCache.h, every 10 s).
// Included before stoveCache.h.

static const uint32_t ROOM_FEED_PUSH_AGE_MS = 1200000;  // sent by Loxone: counts for 20 minutes (a virtual output sends at a change)
static const uint32_t ROOM_FEED_PULL_AGE_MS = 180000;    // asked every minute: 3 minutes without an answer is enough
static bool              roomFeedEnabled = false;
static bool              roomFeedPull = false;          // roomTempInput set: the controller asks it (loxone.h)
// fixed buffers, no String: written by the Loxone task / settings, read by the web server (at worst a mixed text)
static char              rfInputName[84] = "";          // that input (for the status; set by loxone.h)
static char              rfPullError[120] = "";         // last failure of the request, "" = ok (loxone.h)
static volatile int      rfTenths = -1;                 // last value received, x 10 (as Loxone sent it, 0.1 C)
static volatile int      rfRaw = -1;                    // that value for the stove, x 2 (0.5 C steps)
static volatile uint32_t rfAtMs = 0;                    // millis() it came in
static uint32_t          rfCount = 0;                   // values received since start
static pc::RoomFeed      rf;                            // the state (sensor task)
// survives a restart without power loss (OTA, crash): was this controller feeding, and which value
struct RfRtc { uint32_t magic; int32_t raw; };
static RTC_NOINIT_ATTR RfRtc rfRtc;
static const uint32_t RF_RTC_MAGIC = 0x52464431;   // "RFD1"

static uint32_t rfMaxAgeMs() { return roomFeedPull ? ROOM_FEED_PULL_AGE_MS : ROOM_FEED_PUSH_AGE_MS; }
static bool rfFresh() { return rfRaw >= 0 && rfAtMs && millis() - rfAtMs <= rfMaxAgeMs(); }
static bool roomFeedActive() { return rf.feeding(); }
// RAM 0x8F holds the remote's temperature, except while it feeds: then it is the Loxone value and
// the remote's own is not known (API remoteControl null, no history / MQTT / Loxone value)
static bool remoteTempKnown() { return !rf.feeding(); }

static void planWritten(uint8_t type, uint8_t addr);   // stoveCache.h
static void planFeedDue();                              // stoveCache.h

// A new room temperature (°C) from `from` (log); false = outside 5 - 35 C
static bool roomFeedSet(float c, const char* from)
{
    int raw = pc::roomFeedRaw(c);
    if (raw < 0) return false;
    bool changed = raw != rfRaw, wasFresh = rfFresh();
    rfTenths = (int)lroundf(c * 10); rfRaw = raw; rfAtMs = millis(); rfCount++;
    if (changed || !wasFresh) planFeedDue();   // to the stove now, not at the next 10 s
    if (!wasFresh) LOGI("stove", "room temperature from %s: %.1f °C (%.1f °C to the stove)%s", from, rfTenths / 10.0f, raw / 2.0f, roomFeedEnabled ? "" : " (not used: switched off in the Loxone settings)");
    return true;
}

// Group "room feed" (sensor task, bus lock held)
static bool gRoomFeed()
{
    static bool first = true;
    if (first) {   // fed before the restart: its countdowns may still run (pc::RoomFeed::resumeRaw)
        first = false;
        if (rfRtc.magic == RF_RTC_MAGIC && rfRtc.raw >= 10 && rfRtc.raw <= 70) rf.resumeRaw = rfRtc.raw;
        rfRtc.magic = 0;
    }
    bool want = roomFeedEnabled && rfFresh();
    if (!want && !rf.feeding() && rf.resumeRaw < 0) return true;   // nothing to do: no bus traffic
    int ttl = stove.read(ram, remoteControlTTLAddr);
    int cur = stove.read(ram, ambTempRemoteAddr);
    int raw = rfRaw;
    uint32_t now = millis();
    uint8_t before = rf.state;
    bool resuming = rf.resumeRaw >= 0;
    uint8_t w = rf.step(now, want, raw, ttl, cur), ok = 0;
    if ((w & pc::RoomFeed::W_TEMP) && stove.write(ram, ambTempRemoteAddr, (uint8_t)raw)) ok |= pc::RoomFeed::W_TEMP;
    if (w & pc::RoomFeed::W_COUNTERS) {
        bool a = stove.write(ram, remoteControlTTLAddr, pc::RoomFeed::COUNT_FULL);
        bool b = stove.write(ram, 0x6B, pc::RoomFeed::COUNT_FULL);
        if (a && b) ok |= pc::RoomFeed::W_COUNTERS;
    }
    if (w & pc::RoomFeed::W_CLEAR) { stove.write(ram, remoteControlTTLAddr, 0); stove.write(ram, 0x6B, 0); }
    rf.done(ok, raw, now);
    if (rf.feeding()) { rfRtc.raw = rf.written; rfRtc.magic = RF_RTC_MAGIC; } else rfRtc.magic = 0;
    if (w && (w & ~pc::RoomFeed::W_CLEAR) != (ok & ~pc::RoomFeed::W_CLEAR))
        LOGW("stove", "room temperature from Loxone: write to the stove failed (0x%02X of 0x%02X)", ok, w);
    if (before != rf.state) {
        if (rf.feeding() && resuming)
            LOGI("stove", "room temperature from Loxone: carries on after the restart (%.1f °C, countdown %d s)", rf.written / 2.0f, ttl);
        else if (rf.feeding())
            LOGI("stove", "room temperature from Loxone: %.1f °C to the stove, the remote control is not heard", raw / 2.0f);
        else if (rf.state == pc::RoomFeed::REMOTE)
            LOGI("stove", "room temperature from Loxone stopped: the remote control is heard again and regulates");
        else
            LOGI("stove", "room temperature from Loxone stopped: %s - the stove uses its own sensor", !roomFeedEnabled ? "switched off" : roomFeedPull ? "no value from the Miniserver for 3 minutes" : "no value from Loxone for 20 minutes");
    } else if (ok & pc::RoomFeed::W_TEMP) LOGD("stove", "room temperature from Loxone: %.1f °C", raw / 2.0f);
    if (ok & pc::RoomFeed::W_TEMP || w & pc::RoomFeed::W_CLEAR || before != rf.state) planWritten(ram, ambTempRemoteAddr);   // show it at once
    return ttl >= 0 && cur >= 0;
}

// The status, for GET /api/roomtemp, /api/state (temperatures.external) and the Loxone settings
static void roomFeedJson(JsonObject o)
{
    o["enabled"] = roomFeedEnabled;
    o["active"] = rf.feeding();
    const char* st = !roomFeedEnabled ? "off" : rf.feeding() ? "active"
                   : rf.state == pc::RoomFeed::REMOTE ? "remote" : !rfFresh() ? "noValue" : "waiting";
    o["state"] = st;   // off / active / remote (the remote control regulates) / noValue / waiting (until the remote is silent for 4 min)
    // value as received (0.1 C), toStove what the stove gets: it only knows steps of 0.5 C (RAM 0x8F = C x 2)
    if (rfTenths >= 0) o["value"] = rfTenths / 10.0; else o["value"] = nullptr;
    if (rfRaw >= 0) o["toStove"] = rfRaw / 2.0; else o["toStove"] = nullptr;
    if (rfAtMs) o["ageSeconds"] = (millis() - rfAtMs) / 1000; else o["ageSeconds"] = nullptr;
    o["received"] = rfCount;
    o["source"] = roomFeedPull ? "miniserver" : "post";   // asked by the controller / sent to POST /api/roomtemp
    if (roomFeedPull) o["input"] = (const char*)rfInputName; else o["input"] = nullptr;
    if (roomFeedPull && rfPullError[0]) o["error"] = (const char*)rfPullError; else o["error"] = nullptr;
}

// GET /api/roomtemp -> status; POST /api/roomtemp?value=21.5 -> a new room temperature (5 - 35 C)
void handleRouteRoomTemp()
{
    int code = 200;
    const char* result = nullptr;
    if (wm.server->method() == HTTP_POST) {
        if (!wm.server->hasArg("value")) { code = 400; result = "failed - value is required (room temperature in C, 5 - 35)"; }
        else {
            String v = wm.server->arg("value"); v.trim(); v.replace(',', '.');
            char* end = nullptr;
            float c = strtof(v.c_str(), &end);
            if (!v.length() || !end || *end || !roomFeedSet(c, clientIp().c_str())) { code = 400; result = "failed - value must be a temperature of 5 - 35 C"; }
            else result = "success";
        }
    } else if (wm.server->method() != HTTP_GET) { wm.server->send(405); return; }
    StaticJsonDocument<640> json;
    JsonObject o = json.to<JsonObject>();
    if (result) o["result"] = result;
    roomFeedJson(o);
    sendJson(code, json);
}
