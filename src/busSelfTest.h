#pragma once
// Bus self-test: is the interface (cable, optocouplers, polarity) working, and does the stove answer?
//
// The Micronova bus is one wire: the controller hears every byte it sends back (on the
// OpenPelletBridge board through both optocouplers), then the stove's answer. One read of RAM 0x21
// without retries (Stove::selfTest, pc::busCheck) tells them apart:
//   ok         echo and a valid answer
//   noAnswer   echo OK, the stove did not answer (stove off at the mains, wrong cable pair?)
//   noEcho / echoWrong / echoShort   no correct echo: the interface or the cable (not plugged in,
//              an optocoupler, the polarity BOARD_STOVE_UART_INVERT)
//   badAnswer  echo OK, an answer with a wrong checksum (noise)
// Once at the start (sensor task, logged) and on request: GET /api/bus/test.
// While the link is down /api/state serial.problem says which side (from Stove::lastFail).
// Included before stoveCache.h.

struct BusSelfTestResult { bool done; uint8_t result; int value; int received; uint8_t rx[4]; uint32_t echoMs, totalMs; time_t at; uint32_t atMs; };
static BusSelfTestResult busSelfTest = {};

static const char* busResultText(uint8_t r)
{
    switch (r) {
        case pc::BUS_OK:         return "echo OK and the stove answers";
        case pc::BUS_NO_ANSWER:  return "echo OK, the stove does not answer (stove without power, wrong wires?)";
        case pc::BUS_NO_ECHO:    return "no echo: the interface or the cable does not work (not connected, optocoupler, polarity?)";
        case pc::BUS_ECHO_WRONG: return "wrong echo: the line is stuck or the polarity is wrong (interface, cable?)";
        case pc::BUS_ECHO_SHORT: return "echo incomplete: the interface or the cable (contact?)";
        default:                 return "echo OK, the stove's answer has a wrong checksum (noise on the line?)";
    }
}

// Runs the test (takes the bus lock itself) and keeps the result
static const BusSelfTestResult& busSelfTestRun(const char* why)
{
    stoveLockTake();
    Stove::SelfTest t = stove.selfTest(stoveStateAddr);
    if (stoveMutex) xSemaphoreGiveRecursive(stoveMutex);
    BusSelfTestResult r = {};
    r.done = true; r.result = t.result; r.value = t.value; r.received = t.received;
    memcpy(r.rx, t.rx, sizeof(r.rx)); r.echoMs = t.echoMs; r.totalMs = t.totalMs;
    r.at = time(nullptr) > 1700000000 ? time(nullptr) : 0; r.atMs = millis();
    busSelfTest = r;
    if (t.result == pc::BUS_OK) LOGI("stove", "bus self-test (%s): %s (echo after %lu ms, RAM 0x21 = %d)", why, busResultText(t.result), (unsigned long)t.echoMs, t.value);
    else LOGW("stove", "bus self-test (%s): %s (%d of 4 bytes)", why, busResultText(t.result), t.received);
    return busSelfTest;
}

// Which side while the link is down: "interface" (no correct echo), "stove" (no answer), "noise"; null = fine / unknown
static const char* busProblem()
{
    if (!stove.linkDown) return nullptr;
    uint8_t f = stove.lastFail;
    return pc::busInterfaceFault((pc::BusResult)f) ? "interface" : f == pc::BUS_NO_ANSWER ? "stove" : f == pc::BUS_BAD_ANSWER ? "noise" : nullptr;
}

static void busSelfTestJson(JsonObject o)
{
    if (!busSelfTest.done) { o["result"] = nullptr; return; }
    const BusSelfTestResult& r = busSelfTest;
    o["result"] = pc::busResultName((pc::BusResult)r.result);
    o["ok"] = r.result == pc::BUS_OK;
    o["interfaceOk"] = !pc::busInterfaceFault((pc::BusResult)r.result);   // the echo came back correctly
    o["text"] = busResultText(r.result);
    char hex[12] = "";
    for (int i = 0; i < r.received && i < 4; i++) snprintf(hex + i * 2, 3, "%02X", r.rx[i]);
    o["sent"] = "0021";
    o["received"] = hex;
    if (r.received >= 2) o["echoMs"] = r.echoMs; else o["echoMs"] = nullptr;
    if (r.value >= 0) o["value"] = r.value; else o["value"] = nullptr;
    if (r.at) o["t"] = (uint32_t)r.at; else o["t"] = nullptr;
    o["secondsAgo"] = (millis() - r.atMs) / 1000;
}

// GET /api/bus/test: run the self-test now (one read, nothing written)
void handleRouteBusTest()
{
    if (wm.server->method() != HTTP_GET && wm.server->method() != HTTP_POST) { wm.server->send(405); return; }
    busSelfTestRun("on request");
    StaticJsonDocument<512> json;
    JsonObject o = json.to<JsonObject>();
    busSelfTestJson(o);
    sendJson(200, json);
}
