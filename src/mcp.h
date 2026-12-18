#pragma once
// MCP server (Model Context Protocol) on POST /mcp: an AI assistant (Claude Code, Claude
// Desktop, ...) reads the stove and operates it with the same functions as the REST API,
// MQTT and telnet. Streamable HTTP transport: every POST is one JSON-RPC request and gets one
// application/json answer (no SSE stream; GET answers 405 as the spec allows). initialize hands
// out an Mcp-Session-Id, which the client sends with every request after it: that is how the
// web app shows which clients are connected (an unknown id, e.g. after a restart: 404, the
// client starts a new session; DELETE ends one). Same API key as the REST API (authed()).
// Settings (NVS "mcp"): on / off, read only (no set_* tools); GET / POST /api/mcp.
//
// Tools: reading (state, errors, events, pellets, timers) and operating (power, set point,
// flame power, room fan, energy saving, timers). No installer functions (service counter,
// error memory, raw registers): those stay in the web app, the API and telnet.
//
// Split out of main.cpp; included there (single translation unit: the globals live in constants.h).

static const char* const MCP_VERSIONS[] = { "2025-11-25", "2025-06-18", "2025-03-26", "2024-11-05" };   // first = newest

static const char MCP_TOOLS_READ[] = R"JSON({"tools":[
{"name":"get_state","title":"Stove state","description":"Everything the controller knows about the pellet stove right now, the same as GET /api/state: state (0 off, 1 starting, 2 pellet loading, 3 ignition, 4 working, 5 brazier cleaning, 6 final cleaning, 7 standby, 8 alarm, 9 ignition failure, 10 alarm state), temperatures (room, set point, fumes), flame power (setting and actual), room fan, energy saving, current and pending error, warnings, pellets left, counters, remote control, controller. Values not read yet are null. Temperatures in degrees Celsius.","inputSchema":{"type":"object","properties":{}},"annotations":{"readOnlyHint":true,"openWorldHint":false}},
{"name":"get_error_memory","title":"Error memory","description":"The last 5 errors the stove stored (slot 1 = most recent), with code and description. The current error is in get_state.","inputSchema":{"type":"object","properties":{}},"annotations":{"readOnlyHint":true,"openWorldHint":false}},
{"name":"get_events","title":"Event log","description":"State changes and errors with exact times (Unix seconds, oldest first), plus pellet sensor, serial link and room temperature source changes. 'now' is the controller's current Unix time.","inputSchema":{"type":"object","properties":{"hours":{"type":"integer","minimum":1,"maximum":720,"default":24,"description":"How far back"}}},"annotations":{"readOnlyHint":true,"openWorldHint":false}},
{"name":"get_pellets","title":"Pellets","description":"Pellet consumption and the estimated pellets and hours left until the low pellet alarm, as GET /api/pellets.","inputSchema":{"type":"object","properties":{}},"annotations":{"readOnlyHint":true,"openWorldHint":false}},
{"name":"get_timers","title":"Timer programs","description":"The stove's six timer programs PR1 - PR6: enabled, on / off time (HH:MM), week days and the set point, flame power and room fan they use.","inputSchema":{"type":"object","properties":{}},"annotations":{"readOnlyHint":true,"openWorldHint":false}}
]})JSON";
// the operating tools, left out of tools/list while MCP is read only
static const char MCP_TOOLS_WRITE[] = R"JSON(
{"name":"set_power","title":"Switch the stove on or off","description":"Switches the stove on or off. On also works after an error (states 8 - 10). Refused during final cleaning (wait until it is off) and when the pellets are used up. The stove takes minutes to start or stop; follow it with get_state.","inputSchema":{"type":"object","properties":{"on":{"type":"boolean"}},"required":["on"]},"annotations":{"readOnlyHint":false,"destructiveHint":false,"idempotentHint":true,"openWorldHint":false}},
{"name":"set_setpoint","title":"Set point","description":"The room temperature the stove aims for, 7 - 30 degrees Celsius (whole degrees).","inputSchema":{"type":"object","properties":{"celsius":{"type":"integer","minimum":7,"maximum":30}},"required":["celsius"]},"annotations":{"readOnlyHint":false,"destructiveHint":false,"idempotentHint":true,"openWorldHint":false}},
{"name":"set_flame_power","title":"Flame power","description":"Flame power setting 1 - 4. The stove lowers the flame by itself near the set point.","inputSchema":{"type":"object","properties":{"level":{"type":"integer","minimum":1,"maximum":4}},"required":["level"]},"annotations":{"readOnlyHint":false,"destructiveHint":false,"idempotentHint":true,"openWorldHint":false}},
{"name":"set_room_fan","title":"Room fan","description":"Room fan speed: 0 off, 1 - 3.","inputSchema":{"type":"object","properties":{"speed":{"type":"integer","minimum":0,"maximum":3}},"required":["speed"]},"annotations":{"readOnlyHint":false,"destructiveHint":false,"idempotentHint":true,"openWorldHint":false}},
{"name":"set_energy_saving","title":"Energy saving","description":"Energy saving: stop the stove when the room is 'stop_above' degrees above the set point (0 = off), restart it when it is 'restart_below' degrees below (0 = no restart). Give one or both.","inputSchema":{"type":"object","properties":{"stop_above":{"type":"integer","minimum":0,"maximum":3},"restart_below":{"type":"integer","minimum":0,"maximum":3}}},"annotations":{"readOnlyHint":false,"destructiveHint":false,"idempotentHint":true,"openWorldHint":false}},
{"name":"set_timer","title":"Change a timer program","description":"Changes timer program 1 - 6; only the fields given are written (as PATCH /api/timers/prN). Times are HH:MM on a 10 minute boundary, or 'off'.","inputSchema":{"type":"object","properties":{"program":{"type":"integer","minimum":1,"maximum":6},"enabled":{"type":"boolean"},"on":{"type":"string","description":"HH:MM or off"},"off":{"type":"string","description":"HH:MM or off"},"enabled_on":{"type":"object","description":"Week days the program runs","properties":{"monday":{"type":"boolean"},"tuesday":{"type":"boolean"},"wednesday":{"type":"boolean"},"thursday":{"type":"boolean"},"friday":{"type":"boolean"},"saturday":{"type":"boolean"},"sunday":{"type":"boolean"}}},"settings":{"type":"object","properties":{"setpoint":{"type":"integer","minimum":7,"maximum":30},"flame_power":{"type":"integer","minimum":1,"maximum":4},"RoomFanSpeed":{"type":"integer","minimum":0,"maximum":3}}}},"required":["program"]},"annotations":{"readOnlyHint":false,"destructiveHint":false,"idempotentHint":true,"openWorldHint":false}}
)JSON";

static const char MCP_INSTRUCTIONS[] =
    "OpenPelletBridge controls a Micronova based pellet stove. Read with get_state before you change anything. "
    "The stove reacts slowly: a start takes 10 - 20 minutes, a stop ends with a final cleaning of several minutes. "
    "Errors (E1 ...) come from the stove; switching on again after an error is allowed.";

// ---------- settings, sessions, recent calls ----------
struct McpCfg { bool enabled = true; bool readOnly = false; };
static McpCfg mcpCfg;
static bool mcpCfgLoaded = false;
static const McpCfg& mcpConfig()
{
    if (!mcpCfgLoaded) {
        Preferences p; p.begin("mcp", true);
        mcpCfg.enabled = p.getBool("on", true); mcpCfg.readOnly = p.getBool("ro", false);
        p.end(); mcpCfgLoaded = true;
    }
    return mcpCfg;
}
static void mcpConfigSave(const McpCfg& c)
{
    Preferences p; p.begin("mcp", false); p.putBool("on", c.enabled); p.putBool("ro", c.readOnly); p.end();
    mcpCfg = c; mcpCfgLoaded = true;
}
struct McpClient {
    bool used = false, closed = false;
    char sid[33] = "", name[32] = "", ver[16] = "", ip[40] = "", proto[11] = "", lastTool[20] = "";
    uint32_t since = 0, lastMs = 0, calls = 0, writes = 0, errors = 0;
};
static const int MCP_MAX_CLIENTS = 8;
static McpClient mcpClients[MCP_MAX_CLIENTS];
struct McpCall { uint32_t t; char client[24]; char tool[20]; bool ok; uint16_t ms; };
static const int MCP_CALLS = 30;
static McpCall mcpCalls[MCP_CALLS];
static int mcpCallHead = 0, mcpCallCount = 0;
static uint32_t mcpTotCalls = 0, mcpTotWrites = 0, mcpTotErrors = 0;

static McpClient* mcpFindSid(const String& sid)
{
    for (auto& c : mcpClients) if (c.used && sid == c.sid) return &c;
    return nullptr;
}
// a new session: a free slot, else a closed one, else the one not seen for the longest time
static McpClient* mcpNewSession()
{
    McpClient* best = nullptr;
    for (auto& c : mcpClients) {
        if (!c.used) { best = &c; break; }
        if (!best || (c.closed && !best->closed) || (c.closed == best->closed && (int32_t)(c.lastMs - best->lastMs) < 0)) best = &c;
    }
    *best = McpClient();
    best->used = true;
    for (int i = 0; i < 32; i += 8) snprintf(best->sid + i, 9, "%08x", (unsigned)esp_random());
    return best;
}
static void mcpLogCall(McpClient* c, const String& tool, bool ok, uint32_t ms)
{
    bool write = tool.startsWith("set_") && ok;
    mcpTotCalls++; if (write) mcpTotWrites++; if (!ok) mcpTotErrors++;
    if (c) { c->calls++; if (write) c->writes++; if (!ok) c->errors++; strlcpy(c->lastTool, tool.c_str(), sizeof(c->lastTool)); }
    McpCall& e = mcpCalls[mcpCallHead];
    e.t = time(nullptr); e.ok = ok; e.ms = ms > 65535 ? 65535 : ms;
    strlcpy(e.client, c && c->name[0] ? c->name : clientIp().c_str(), sizeof(e.client));
    strlcpy(e.tool, tool.c_str(), sizeof(e.tool));
    mcpCallHead = (mcpCallHead + 1) % MCP_CALLS;
    if (mcpCallCount < MCP_CALLS) mcpCallCount++;
}

// ---------- answers ----------
static String mcpJsonString(const char* s)
{
    StaticJsonDocument<16> d;
    d.set(s);   // a const char* is kept as a pointer: not copied
    String out;
    serializeJson(d, out);
    return out;
}
static void mcpSend(const String& idJson, const String& resultJson)
{
    String out;
    out.reserve(resultJson.length() + idJson.length() + 40);
    out = "{\"jsonrpc\":\"2.0\",\"id\":";
    out += idJson; out += ",\"result\":"; out += resultJson; out += "}";
    httpSendLarge(200, "application/json", (const uint8_t*)out.c_str(), out.length());
}
static void mcpError(const String& idJson, int code, const char* msg, int http = 200)
{
    String out = "{\"jsonrpc\":\"2.0\",\"id\":" + idJson + ",\"error\":{\"code\":" + String(code) + ",\"message\":" + mcpJsonString(msg) + "}}";
    wm.server->send(http, "application/json", out);
}
// A tool result: the text (JSON) for the assistant; isError for a refused or failed action
static String mcpToolResult(const String& text, bool isError)
{
    String out;
    out.reserve(text.length() + text.length() / 8 + 64);
    out = "{\"content\":[{\"type\":\"text\",\"text\":";
    out += mcpJsonString(text.c_str());
    out += "}],\"isError\":";
    out += isError ? "true}" : "false}";
    return out;
}

// ---------- stove bus ----------
// Tools that talk to the stove take the lock like withStoveLock() (main.cpp); writes are logged with this source
static bool mcpLock(String& err)
{
    if (stove.linkDown) { err = "The stove does not answer (serial connection) - try again later"; return false; }
    if (!stoveLockTake(3000)) { err = "Stove bus busy, try again"; return false; }
    return true;
}
static void mcpUnlock() { if (stoveMutex) xSemaphoreGiveRecursive(stoveMutex); }

// An integer argument within [lo, hi]; false with an error text when missing or wrong
static bool mcpInt(JsonObject args, const char* key, int lo, int hi, int& out, String& err)
{
    JsonVariant v = args[key];
    if (v.isNull()) { err = String("'") + key + "' is required"; return false; }
    float f = v.as<float>();
    if (!(v.is<int>() || v.is<float>()) || f != (int)f || f < lo || f > hi) { err = String("'") + key + "' must be a whole number " + lo + " - " + hi; return false; }
    out = (int)f;
    return true;
}
static String mcpActionText(bool ok, const String& result, const char* key = nullptr, int value = 0)
{
    String s = "{\"ok\":"; s += ok ? "true" : "false";
    s += ",\"result\":" + mcpJsonString(result.c_str());
    if (key) { s += ",\""; s += key; s += "\":"; s += value; }
    return s + "}";
}

// ---------- tools ----------
// Returns the tool result (mcpToolResult); unknown tool: empty (a protocol error)
static String mcpCallTool(const String& name, JsonObject args)
{
    if (name == "get_state") {
        DynamicJsonDocument json(STATUS_JSON_SIZE);
        if (json.capacity() == 0) return mcpToolResult("not enough memory, try again", true);
        statusJson(json);
        String out; serializeJson(json, out);
        return mcpToolResult(out, false);
    }
    if (name == "get_error_memory") {
        StaticJsonDocument<768> json;
        JsonArray a = json.createNestedArray("errorMemory");
        for (int i = 0; i < 5; i++) {
            JsonObject e = a.createNestedObject();
            e["slot"] = i + 1;
            e["id"] = cachedErrors[i];
            if (cachedErrors[i]) { e["error"] = getErrorCode(cachedErrors[i]); e["desc"] = getErrorDesc(cachedErrors[i]); }
            else e["error"] = nullptr;
        }
        String out; serializeJson(json, out);
        return mcpToolResult(out, false);
    }
    if (name == "get_events") {
        int hours = 24;
        String err;
        if (!args["hours"].isNull() && !mcpInt(args, "hours", 1, 720, hours, err)) return mcpToolResult(err, true);
        uint32_t now = time(nullptr), since = now - (uint32_t)hours * 3600UL;
        String out = "{\"now\":" + String(now) + ",\"events\":[";
        bool first = true;
        int start = (evtHead - evtCount + EVT_SIZE) % EVT_SIZE;
        for (int i = 0; i < evtCount; i++) {
            const StateEvent& e = evts[(start + i) % EVT_SIZE];
            if (e.t < since) continue;
            char row[96];
            eventJsonRow(e, first, row, sizeof(row));
            out += row; first = false;
        }
        out += "]}";
        return mcpToolResult(out, false);
    }
    if (name == "get_pellets") {
        DynamicJsonDocument json(4096);
        if (json.capacity() == 0) return mcpToolResult("not enough memory, try again", true);
        pelletsJson(json.to<JsonObject>(), true);
        String out; serializeJson(json, out);
        return mcpToolResult(out, false);
    }
    if (name == "get_timers") {
        String err;
        if (!mcpLock(err)) return mcpToolResult(err, true);   // a program not read yet is read from the stove
        DynamicJsonDocument json(2560);
        JsonObject timers = json.createNestedObject("timers");
        const char* prNames[6] = {"PR1", "PR2", "PR3", "PR4", "PR5", "PR6"};
        for (int i = 0; i < 6; i++) serializeTimerToJson(i, timers.createNestedObject(prNames[i]), false);
        mcpUnlock();
        String out; serializeJson(json, out);
        return mcpToolResult(out, false);
    }

    // operating: validate first, then take the bus
    if (name.startsWith("set_") && mcpConfig().readOnly)
        return mcpToolResult("MCP is read only: operating the stove is switched off in the web app (Device > MCP)", true);
    String err;
    int v = 0, v2 = -1;
    if (name == "set_power") {
        if (!args["on"].is<bool>()) return mcpToolResult("'on' must be true or false", true);
    } else if (name == "set_setpoint") { if (!mcpInt(args, "celsius", 7, 30, v, err)) return mcpToolResult(err, true); }
    else if (name == "set_flame_power") { if (!mcpInt(args, "level", 1, 4, v, err)) return mcpToolResult(err, true); }
    else if (name == "set_room_fan") { if (!mcpInt(args, "speed", 0, 3, v, err)) return mcpToolResult(err, true); }
    else if (name == "set_energy_saving") {
        v = -1;
        if (!args["stop_above"].isNull() && !mcpInt(args, "stop_above", 0, 3, v, err)) return mcpToolResult(err, true);
        if (!args["restart_below"].isNull() && !mcpInt(args, "restart_below", 0, 3, v2, err)) return mcpToolResult(err, true);
        if (v < 0 && v2 < 0) return mcpToolResult("give 'stop_above' and / or 'restart_below'", true);
    } else if (name == "set_timer") {
        if (!mcpInt(args, "program", 1, 6, v, err)) return mcpToolResult(err, true);
        args.remove("program");
        err = validateTimerJson((String("PR") + v).c_str(), args);
        if (err.length()) return mcpToolResult(err, true);
    } else return String();

    if (!mcpLock(err)) return mcpToolResult(err, true);
    char src[96];
    snprintf(src, sizeof(src), "MCP %s (%s)", clientIp().c_str(), name.c_str());
    CmdSource cs(src);
    String text;
    bool ok = false;
    if (name == "set_power") {
        int code = 0;
        String r = args["on"].as<bool>() ? doStoveOn(code) : doStoveOff(code);
        ok = code < 300;
        getStoveState();
        text = "{\"ok\":" + String(ok ? "true" : "false") + ",\"result\":" + mcpJsonString(r.c_str()) +
               ",\"stoveState\":" + String(stoveState) + ",\"state\":" + mcpJsonString(StoveStateStr) + "}";
    } else if (name == "set_setpoint") {
        ok = stove.write(eeprom, TempSetpointAddr, (byte)v);
        if (ok) setPointTemp = v;
        getTempSetpoint();
        text = mcpActionText(ok, ok ? "success" : "the stove did not confirm the write", "setpoint", (int)setPointTemp);
    } else if (name == "set_flame_power") {
        ok = setFlamePower(v);
        getFlamePower();
        text = mcpActionText(ok, ok ? "success" : "the stove did not confirm the write", "flamePower", flamePower);
    } else if (name == "set_room_fan") {
        ok = setRoomFanSpeed(v);
        getRoomFanSpeed();
        text = mcpActionText(ok, ok ? "success" : "the stove did not confirm the write", "roomFan", roomFanSpeed);
    } else if (name == "set_energy_saving") {
        ok = (v < 0 || setEnergySavingStop(v)) && (v2 < 0 || setEnergySavingStart(v2));
        text = "{\"ok\":" + String(ok ? "true" : "false") + ",\"result\":\"" + (ok ? "success" : "the stove did not confirm the write") +
               "\",\"stopAbove\":" + String(energySavingStop) + ",\"restartBelow\":" + String(energySavingStart) + "}";
    } else {   // set_timer
        int idx = v - 1;
        applyTimerJson(idx, args);
        DynamicJsonDocument json(512);
        ok = serializeTimerToJson(idx, json.createNestedObject(String("PR") + v), true);   // read back from the stove
        String t; serializeJson(json, t);
        text = "{\"ok\":" + String(ok ? "true" : "false") + ",\"timer\":" + t + "}";
    }
    mcpUnlock();
    return mcpToolResult(text, !ok);
}

// ---------- the endpoint ----------
void handleRouteMcp()
{
    if (!mcpConfig().enabled) {
        wm.server->send(403, "application/json", "{\"error\":\"MCP is switched off (web app: Device > MCP, or POST /api/mcp?enabled=true)\"}");
        return;
    }
    String sid = wm.server->header("Mcp-Session-Id");
    if (wm.server->method() == HTTP_DELETE && sid.length()) {   // the client ends its session
        McpClient* c = mcpFindSid(sid);
        if (!c) { wm.server->send(404, "application/json", "{\"error\":\"Unknown session\"}"); return; }
        c->closed = true; c->lastMs = millis();
        LOGI("http", "MCP client %s closed its session", c->name[0] ? c->name : c->ip);
        wm.server->send(200, "application/json", "{}");
        return;
    }
    if (wm.server->method() != HTTP_POST) {
        wm.server->sendHeader("Allow", "POST");
        wm.server->send(405, "application/json", "{\"error\":\"MCP: POST JSON-RPC to /mcp (no SSE stream)\"}");
        return;
    }
    // DNS rebinding: a browser page of another site must not reach the stove (needed when the API key is optional)
    String origin = wm.server->header("Origin");
    if (origin.length()) {
        int p = origin.indexOf("://");
        String host = p >= 0 ? origin.substring(p + 3) : origin;
        if (host != wm.server->hostHeader()) {
            LOGW("http", "403 /mcp from %s: Origin %s", clientIp().c_str(), origin.c_str());
            wm.server->send(403, "application/json", "{\"error\":\"Origin not allowed\"}");
            return;
        }
    }
    DynamicJsonDocument req(2048);
    DeserializationError de = deserializeJson(req, wm.server->arg("plain"));
    if (de) { mcpError("null", -32700, "Parse error", 400); return; }
    if (!req.is<JsonObject>()) { mcpError("null", -32600, "Invalid request (batches are not supported)", 400); return; }
    const char* method = req["method"] | "";
    if (!req.containsKey("id")) {   // a notification (notifications/initialized, cancelled ...) or a response: nothing to answer
        wm.server->send(202);
        return;
    }
    String id; serializeJson(req["id"], id);

    // the client: by its session id; a client that sends none: the last session from its address
    McpClient* client = nullptr;
    if (sid.length() && strcmp(method, "initialize")) {
        client = mcpFindSid(sid);
        if (!client) { mcpError(id, -32001, "Session not found - initialize again", 404); return; }   // e.g. after a restart
    } else if (!sid.length()) {
        String ip = clientIp();
        for (auto& c : mcpClients) if (c.used && !c.closed && ip == c.ip && (!client || (int32_t)(c.lastMs - client->lastMs) > 0)) client = &c;
    }
    if (client) { client->lastMs = millis(); client->closed = false; strlcpy(client->ip, clientIp().c_str(), sizeof(client->ip)); }

    if (!strcmp(method, "initialize")) {
        const char* want = req["params"]["protocolVersion"] | "";
        const char* ver = MCP_VERSIONS[0];
        for (const char* v : MCP_VERSIONS) if (!strcmp(want, v)) ver = v;
        String r = String("{\"protocolVersion\":\"") + ver + "\",\"capabilities\":{\"tools\":{\"listChanged\":false}},"
                   "\"serverInfo\":{\"name\":\"openpelletbridge\",\"title\":\"OpenPelletBridge pellet stove\",\"version\":" + mcpJsonString(BUILD_VERSION) + "},"
                   "\"instructions\":" + mcpJsonString(MCP_INSTRUCTIONS) + "}";
        McpClient* c = mcpNewSession();
        strlcpy(c->name, req["params"]["clientInfo"]["name"] | "?", sizeof(c->name));
        strlcpy(c->ver, req["params"]["clientInfo"]["version"] | "", sizeof(c->ver));
        strlcpy(c->ip, clientIp().c_str(), sizeof(c->ip));
        strlcpy(c->proto, ver, sizeof(c->proto));
        c->since = time(nullptr); c->lastMs = millis();
        LOGI("http", "MCP client %s %s (protocol %s) from %s", c->name, c->ver, ver, c->ip);
        wm.server->sendHeader("Mcp-Session-Id", c->sid);
        mcpSend(id, r);
    } else if (!strcmp(method, "ping")) {
        mcpSend(id, "{}");
    } else if (!strcmp(method, "tools/list")) {
        String r = MCP_TOOLS_READ;
        if (!mcpConfig().readOnly) { r.remove(r.length() - 2); r += ","; r += MCP_TOOLS_WRITE; r += "]}"; }
        mcpSend(id, r);
    } else if (!strcmp(method, "tools/call")) {
        String name = req["params"]["name"] | "";
        StaticJsonDocument<16> none;
        JsonObject args = req["params"]["arguments"].is<JsonObject>() ? req["params"]["arguments"].as<JsonObject>() : none.to<JsonObject>();
        uint32_t t0 = millis();
        String r = mcpCallTool(name, args);
        if (!r.length()) { mcpError(id, -32602, (String("Unknown tool: ") + name).c_str()); return; }
        bool ok = r.endsWith("\"isError\":false}");
        mcpLogCall(client, name, ok, millis() - t0);
        LOGD("http", "MCP %s from %s: %s", name.c_str(), client && client->name[0] ? client->name : clientIp().c_str(), ok ? "ok" : "error");
        mcpSend(id, r);
    } else if (!strcmp(method, "resources/list") || !strcmp(method, "prompts/list")) {
        mcpSend(id, !strcmp(method, "resources/list") ? "{\"resources\":[]}" : "{\"prompts\":[]}");
    } else {
        mcpError(id, -32601, "Method not found");
    }
}

// GET /api/mcp: settings, clients (sessions) and the recent tool calls; POST enabled / readOnly
void handleRouteMcpStatus()
{
    McpCfg c = mcpConfig();
    int code = 200;
    DynamicJsonDocument json(6144);
    if (wm.server->method() == HTTP_POST) {
        String err;
        for (const char* k : { "enabled", "readOnly" }) {
            if (!wm.server->hasArg(k)) continue;
            int b = pc::parseOnOff(wm.server->arg(k).c_str());
            if (b < 0) { err = String(k) + " must be true / false"; break; }
            (!strcmp(k, "enabled") ? c.enabled : c.readOnly) = b == 1;
        }
        if (err.length()) { json["result"] = "failed - " + err; code = 400; }
        else {
            mcpConfigSave(c);
            LOGI("sys", "MCP %s, %s, by %s", c.enabled ? "on" : "off", c.readOnly ? "read only" : "read and operate", clientIp().c_str());
            json["result"] = "success";
        }
    } else if (wm.server->method() != HTTP_GET) { wm.server->send(405); return; }
    json["enabled"] = c.enabled;
    json["readOnly"] = c.readOnly;
    json["path"] = "/mcp";
    JsonObject tot = json.createNestedObject("totals");
    tot["calls"] = mcpTotCalls; tot["writes"] = mcpTotWrites; tot["errors"] = mcpTotErrors;
    JsonArray cl = json.createNestedArray("clients");
    uint32_t now = millis();
    for (auto& m : mcpClients) {
        if (!m.used) continue;
        JsonObject o = cl.createNestedObject();
        o["name"] = m.name; o["version"] = m.ver; o["ip"] = m.ip; o["protocol"] = m.proto;
        if (m.since > 1700000000) o["since"] = m.since; else o["since"] = nullptr;
        uint32_t ago = (now - m.lastMs) / 1000;
        o["lastSeenSecondsAgo"] = ago;
        o["state"] = m.closed ? "closed" : ago < 120 ? "active" : "connected";
        o["calls"] = m.calls; o["writes"] = m.writes; o["errors"] = m.errors;
        if (m.lastTool[0]) o["lastTool"] = m.lastTool; else o["lastTool"] = nullptr;
    }
    JsonArray ca = json.createNestedArray("calls");   // newest first
    for (int i = 0; i < mcpCallCount; i++) {
        const McpCall& e = mcpCalls[(mcpCallHead - 1 - i + MCP_CALLS) % MCP_CALLS];
        JsonObject o = ca.createNestedObject();
        o["t"] = e.t; o["client"] = e.client; o["tool"] = e.tool; o["ok"] = e.ok; o["ms"] = e.ms;
    }
    sendJson(code, json);
}
