#pragma once
// Full backup of the controller: every setting it stores (the NVS namespaces below) and every
// file on SPIFFS (history, events, pellet days, Loxone caches, ...). The web app puts it in its
// backup file next to the stove settings and timers (read from the stove).
//
//   GET  /api/backup                     -> {"nvs":{ns:{key:{"t":type,"v":value}}},"files":{path:base64}}
//                                           everything, also the API key, the MQTT and Loxone
//                                           passwords and the HTTPS key: keep the file safe
//   POST /api/backup/nvs?ns=<namespace>  body {key:{"t","v"}}: written into that namespace (merged:
//                                           keys not in the body stay)
//   POST /api/backup/file?path=/<name>   multipart upload: the file, replaced as a whole
// All three always need the API key (X-API-Key), also when the rest of the API is open: the
// backup holds the passwords. A restart applies it (the web app restarts after a restore). Not in a backup: the WiFi network
// and password (set in the config portal), firmware install / trial state.
#include <nvs.h>
#include <mbedtls/base64.h>

static const char* const BK_NS[] = { "net", "auth", "https", "telnet", "mqtt", "loxone", "push", "leds", "buzzer", "mcp",
                                     "pellet", "pelcost", "plan", "log", "fwupd" };
// fwupd: only the auto-check setting; the rest is install / trial state of this controller
static bool bkKeyWanted(const char* ns, const char* key) { return strcmp(ns, "fwupd") || !strcmp(key, "auto"); }
static bool bkNsKnown(const char* ns) { for (auto n : BK_NS) if (!strcmp(n, ns)) return true; return false; }

static void bkJsonStr(String& out, const char* s, size_t n)
{
    out += '"';
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (c == '"' || c == '\\') { out += '\\'; out += c; }
        else if ((uint8_t)c < 0x20) { char e[8]; snprintf(e, sizeof(e), "\\u%04x", (uint8_t)c); out += e; }
        else out += c;
    }
    out += '"';
}
static void bkB64(String& out, const uint8_t* p, size_t n)
{
    size_t olen = 0;
    mbedtls_base64_encode(nullptr, 0, &olen, p, n);
    char* b = (char*)malloc(olen + 1);
    if (!b) return;
    if (mbedtls_base64_encode((unsigned char*)b, olen + 1, &olen, p, n) == 0) { b[olen] = 0; out += b; }
    free(b);
}

// One NVS entry as {"t":..,"v":..}; false if it could not be read
static bool bkNvsValue(String& out, nvs_handle_t h, const nvs_entry_info_t& e)
{
    char num[24];
    auto numOut = [&](const char* t, const char* v) { out += "{\"t\":\""; out += t; out += "\",\"v\":"; out += v; out += '}'; };
    switch (e.type) {
    case NVS_TYPE_U8:  { uint8_t v;  if (nvs_get_u8(h, e.key, &v))  return false; snprintf(num, sizeof(num), "%u", v); numOut("u8", num); break; }
    case NVS_TYPE_I8:  { int8_t v;   if (nvs_get_i8(h, e.key, &v))  return false; snprintf(num, sizeof(num), "%d", v); numOut("i8", num); break; }
    case NVS_TYPE_U16: { uint16_t v; if (nvs_get_u16(h, e.key, &v)) return false; snprintf(num, sizeof(num), "%u", v); numOut("u16", num); break; }
    case NVS_TYPE_I16: { int16_t v;  if (nvs_get_i16(h, e.key, &v)) return false; snprintf(num, sizeof(num), "%d", v); numOut("i16", num); break; }
    case NVS_TYPE_U32: { uint32_t v; if (nvs_get_u32(h, e.key, &v)) return false; snprintf(num, sizeof(num), "%lu", (unsigned long)v); numOut("u32", num); break; }
    case NVS_TYPE_I32: { int32_t v;  if (nvs_get_i32(h, e.key, &v)) return false; snprintf(num, sizeof(num), "%ld", (long)v); numOut("i32", num); break; }
    case NVS_TYPE_U64: { uint64_t v; if (nvs_get_u64(h, e.key, &v)) return false; snprintf(num, sizeof(num), "%llu", (unsigned long long)v); numOut("u64", num); break; }
    case NVS_TYPE_I64: { int64_t v;  if (nvs_get_i64(h, e.key, &v)) return false; snprintf(num, sizeof(num), "%lld", (long long)v); numOut("i64", num); break; }
    case NVS_TYPE_STR: {
        size_t n = 0;
        if (nvs_get_str(h, e.key, nullptr, &n) || !n) return false;
        char* b = (char*)malloc(n);
        if (!b) return false;
        bool ok = nvs_get_str(h, e.key, b, &n) == ESP_OK;
        if (ok) { out += "{\"t\":\"str\",\"v\":"; bkJsonStr(out, b, strlen(b)); out += '}'; }
        free(b);
        return ok;
    }
    case NVS_TYPE_BLOB: {
        size_t n = 0;
        if (nvs_get_blob(h, e.key, nullptr, &n)) return false;
        uint8_t* b = (uint8_t*)malloc(n ? n : 1);
        if (!b) return false;
        bool ok = nvs_get_blob(h, e.key, b, &n) == ESP_OK;
        if (ok) { out += "{\"t\":\"blob\",\"v\":\""; bkB64(out, b, n); out += "\"}"; }
        free(b);
        return ok;
    }
    default: return false;
    }
    return true;
}

void handleRouteBackup()
{
    if (wm.server->method() != HTTP_GET) { wm.server->send(405); return; }
    if (!requestHasValidKey()) { wm.server->send(401, "application/json; charset=utf-8", "{\"error\":\"The backup needs the API key (X-API-Key)\"}"); return; }
    wm.server->setContentLength(CONTENT_LENGTH_UNKNOWN);
    wm.server->send(200, "application/json; charset=utf-8", "");
    String out;
    out.reserve(2048);
    out += "{\"firmware\":\""; out += BUILD_VERSION; out += "\",\"nvs\":{";
    bool firstNs = true;
    for (auto ns : BK_NS) {
        nvs_handle_t h;
        if (nvs_open(ns, NVS_READONLY, &h) != ESP_OK) continue;   // never written: not there
        out += firstNs ? "\"" : ",\""; out += ns; out += "\":{";
        firstNs = false;
        bool first = true;
        nvs_iterator_t it = nvs_entry_find("nvs", ns, NVS_TYPE_ANY);
        while (it) {
            nvs_entry_info_t e;
            nvs_entry_info(it, &e);
            it = nvs_entry_next(it);
            if (!bkKeyWanted(ns, e.key)) continue;
            size_t mark = out.length();
            out += first ? "\"" : ",\""; out += e.key; out += "\":";
            if (bkNvsValue(out, h, e)) first = false;
            else out.remove(mark);
            if (out.length() > 1500) httpSendChunk(out);
        }
        nvs_close(h);
        out += '}';
    }
    out += "},\"files\":{";
    bool firstFile = true;
    if (spiffsMounted) {
        File root = SPIFFS.open("/");
        for (File f = root.openNextFile(); f; f = root.openNextFile()) {
            String name = f.name();
            if (!name.startsWith("/")) name = "/" + name;
            if (name.endsWith(".tmp")) { f.close(); continue; }
            out += firstFile ? "\"" : ",\""; out += name; out += "\":\"";
            firstFile = false;
            uint8_t buf[768];   // a multiple of 3: base64 pieces join without padding
            size_t n;
            while ((n = f.read(buf, sizeof(buf))) > 0) {
                bkB64(out, buf, n);
                if (out.length() > 1500) httpSendChunk(out);
                if (httpStalled) break;
            }
            out += '"';
            f.close();
            if (httpStalled) break;
        }
    }
    out += "}}";
    httpSendChunk(out);
    httpEndChunks();
    LOGI("sys", "backup read by %s", clientIp().c_str());
}

// POST /api/backup/nvs?ns=..: the body {key:{"t","v"}} into that namespace
void handleRouteBackupNvs()
{
    if (!requestHasValidKey()) { wm.server->send(401, "application/json; charset=utf-8", "{\"error\":\"A restore needs the API key (X-API-Key)\"}"); return; }
    String ns = wm.server->arg("ns"), body = wm.server->arg("plain");
    if (!bkNsKnown(ns.c_str())) { wm.server->send(400, "application/json; charset=utf-8", "{\"result\":\"failed - unknown namespace\"}"); return; }
    DynamicJsonDocument doc(body.length() * 2 + 512);
    if (deserializeJson(doc, body) || !doc.is<JsonObject>()) { wm.server->send(400, "application/json; charset=utf-8", "{\"result\":\"failed - expected a JSON object\"}"); return; }
    nvs_handle_t h;
    if (nvs_open(ns.c_str(), NVS_READWRITE, &h) != ESP_OK) { wm.server->send(500, "application/json; charset=utf-8", "{\"result\":\"failed - NVS\"}"); return; }
    int written = 0, skipped = 0;
    for (JsonPair kv : doc.as<JsonObject>()) {
        const char* key = kv.key().c_str();
        String t = kv.value()["t"] | "";
        JsonVariant v = kv.value()["v"];
        if (strlen(key) > 15 || !bkKeyWanted(ns.c_str(), key) || v.isNull()) { skipped++; continue; }
        esp_err_t r = ESP_ERR_INVALID_ARG;
        if (t == "u8") r = nvs_set_u8(h, key, v.as<uint8_t>());
        else if (t == "i8") r = nvs_set_i8(h, key, v.as<int8_t>());
        else if (t == "u16") r = nvs_set_u16(h, key, v.as<uint16_t>());
        else if (t == "i16") r = nvs_set_i16(h, key, v.as<int16_t>());
        else if (t == "u32") r = nvs_set_u32(h, key, v.as<uint32_t>());
        else if (t == "i32") r = nvs_set_i32(h, key, v.as<int32_t>());
        else if (t == "u64") r = nvs_set_u64(h, key, v.as<uint64_t>());
        else if (t == "i64") r = nvs_set_i64(h, key, v.as<int64_t>());
        else if (t == "str") r = nvs_set_str(h, key, v.as<const char*>());
        else if (t == "blob") {
            const char* b64 = v.as<const char*>();
            size_t n = 0, bl = b64 ? strlen(b64) : 0;
            mbedtls_base64_decode(nullptr, 0, &n, (const unsigned char*)b64, bl);
            uint8_t* b = (uint8_t*)malloc(n ? n : 1);
            if (b && mbedtls_base64_decode(b, n, &n, (const unsigned char*)b64, bl) == 0) r = nvs_set_blob(h, key, b, n);
            free(b);
        }
        if (r == ESP_OK) written++; else skipped++;
    }
    nvs_commit(h);
    nvs_close(h);
    LOGI("sys", "backup restore: NVS '%s', %d value(s) written, %d skipped (%s)", ns.c_str(), written, skipped, clientIp().c_str());
    char out[96];
    snprintf(out, sizeof(out), "{\"result\":\"success\",\"written\":%d,\"skipped\":%d}", written, skipped);
    wm.server->send(200, "application/json; charset=utf-8", out);
}

// POST /api/backup/file?path=/..: multipart upload, written to <path>.tmp and renamed at the end
static File bkFile;
static String bkPath, bkErr;
static size_t bkBytes = 0;
static bool bkPathOk(const String& p) { return p.length() > 1 && p.length() < 32 && p[0] == '/' && p.indexOf("..") < 0 && p.indexOf('/', 1) < 0 && !p.endsWith(".tmp"); }
void handleBackupFileUpload()
{
    HTTPUpload& up = wm.server->upload();
    if (up.status == UPLOAD_FILE_START) {
        bkPath = wm.server->arg("path"); bkErr = ""; bkBytes = 0;
        if (!requestHasValidKey()) { bkErr = "unauthorised"; return; }
        if (!spiffsMounted || !bkPathOk(bkPath)) { bkErr = "invalid path"; return; }
        bkFile = SPIFFS.open(bkPath + ".tmp", "w");
        if (!bkFile) bkErr = "cannot write SPIFFS";
    } else if (up.status == UPLOAD_FILE_WRITE) {
        if (bkErr.length() || !bkFile) return;
        if (bkFile.write(up.buf, up.currentSize) != up.currentSize) { bkErr = "SPIFFS full"; bkFile.close(); SPIFFS.remove(bkPath + ".tmp"); return; }
        bkBytes += up.currentSize;
    } else if (up.status == UPLOAD_FILE_END || up.status == UPLOAD_FILE_ABORTED) {
        if (bkFile) bkFile.close();
        if (up.status == UPLOAD_FILE_ABORTED) { bkErr = "upload aborted"; SPIFFS.remove(bkPath + ".tmp"); return; }
        if (bkErr.length()) return;
        SPIFFS.remove(bkPath);
        if (!SPIFFS.rename(bkPath + ".tmp", bkPath)) bkErr = "rename failed";
    }
}
void handleBackupFileDone()
{
    if (bkErr == "unauthorised") { wm.server->send(401, "application/json; charset=utf-8", "{\"error\":\"A restore needs the API key (X-API-Key)\"}"); return; }
    if (bkErr.length() || !bkPath.length()) {
        String e = bkErr.length() ? bkErr : String("no file received (multipart field \"file\")");
        wm.server->send(400, "application/json; charset=utf-8", "{\"result\":\"failed - " + e + "\"}");
        return;
    }
    LOGI("sys", "backup restore: %s, %u bytes (%s)", bkPath.c_str(), (unsigned)bkBytes, clientIp().c_str());
    wm.server->send(200, "application/json; charset=utf-8", "{\"result\":\"success\",\"bytes\":" + String((unsigned)bkBytes) + "}");
    bkPath = "";
}
