#pragma once
// Web Push (RFC 8030 / 8291 / 8292): notifications on a phone, also when the web app is closed.
// iPhone / iPad: iOS 16.4+, only for the web app added to the home screen, opened over HTTPS with
// a certificate the device trusts (/https.mobileconfig). Chrome, Firefox and Android work the
// same way (their own push services).
//
//   1. The browser subscribes with our VAPID public key (P-256, made here once, kept in NVS
//      "push"): it gets an endpoint at its push service and two keys (p256dh, auth), which the
//      web app hands to POST /api/push/subscribe (kept in NVS, at most PUSH_MAX devices).
//   2. A message is encrypted per device (RFC 8291, aes128gcm: ECDH with its p256dh, HKDF with
//      its auth secret, AES-128-GCM) and POSTed to its endpoint over TLS with a VAPID JWT (ES256).
//   3. The service worker (/sw.js) shows it; a tap opens the web app.
// The sending runs in its own task, started for a message and gone when all is sent (its 12 KB
// stack is not held while idle). Only one TLS connection fits in memory: while it runs the
// HTTPS server hands back its buffers and takes no new session (a few seconds), as for the GitHub
// update (pushBusy, https.h). A device whose subscription is gone (404 / 410) is removed.
//
//   GET  /api/push                 {publicKey, events: [...], devices: [...], last: {...}, busy}
//   POST /api/push/subscribe       body {"subscription": PushSubscription.toJSON(), "name": "..",
//                                  "lang": "nl" | "en", "events": [ids]} (events: default when left out)
//   POST /api/push/device          ?id=<n> | endpoint=<..> & events=<id,id,..> & lang=nl|en & name=..
//   POST /api/push/unsubscribe     ?endpoint=<endpoint> (this device) or ?id=<n>
//   POST /api/push/test            [?critical=true][&id=<n>]: a test message (202; the result in GET)
// Events (PUSH_EV, chosen per device): error, pelletsOut and link are critical: "❗" in the title,
// Urgency high, and on Android / Chrome the message stays until it is tapped away and vibrates.
// iOS has no critical alerts for web apps (they need an Apple entitlement for native apps).
//   GET  /sw.js                    the service worker (public)
#include <Preferences.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <mbedtls/ecp.h>
#include <mbedtls/ecdh.h>
#include <mbedtls/ecdsa.h>
#include <mbedtls/gcm.h>
#include <mbedtls/md.h>
#include <mbedtls/base64.h>
#include <esp_random.h>

static const int PUSH_MAX = 5;
static const size_t PUSH_MIN_FREE = 45 * 1024, PUSH_MIN_BLOCK = 20 * 1024;   // checked before each TLS connection
static const char* const PUSH_SUB = "https://github.com/netdata-be/PalletHeater-REST-API";   // VAPID "sub": no personal data

enum PushEv : uint8_t { PE_ERROR, PE_PELLETS_OUT, PE_LINK, PE_REMOTE, PE_PELLETS_LOW, PE_COUNTDOWN, PE_ONOFF, PE_COUNT, PE_TEST = 15 };
struct PushEvDef { const char* id; bool critical; bool def; const char* en; const char* nl; };
static const PushEvDef PUSH_EV[PE_COUNT] = {
    { "error",      true,  true,  "Stove error / alarm",           "Fout / alarm van de kachel" },
    { "pelletsOut", true,  true,  "Pellets used up",               "Pellets op" },
    { "link",       true,  true,  "No connection with the stove",  "Geen verbinding met de kachel" },
    { "remote",     false, true,  "Remote control not heard",      "Afstandsbediening niet gehoord" },
    { "pelletsLow", false, true,  "Pellets running low",           "Pellets bijna op" },
    { "countdown",  false, false, "Error counting down",           "Fout telt af" },
    { "onOff",      false, false, "Stove on / off",                "Kachel aan / uit" },
};
static uint16_t pushEvDefault() { uint16_t m = 0; for (int i = 0; i < PE_COUNT; i++) if (PUSH_EV[i].def) m |= 1 << i; return m; }
static int pushEvIndex(const String& id) { for (int i = 0; i < PE_COUNT; i++) if (id == PUSH_EV[i].id) return i; return -1; }
struct PushDevice { String endpoint, p256dh, auth, name; uint32_t since = 0; uint16_t events = 0; bool nl = true; };
static PushDevice pushDev[PUSH_MAX];
static int pushDevN = 0;
static uint8_t pushKey[32];            // VAPID private key
static uint8_t pushPub[65];            // its public key, uncompressed
static bool pushKeyOk = false;
static SemaphoreHandle_t pushMux = nullptr;
struct PushMsg { uint8_t ev = PE_TEST; bool critical = false; int only = -1; String titleEn, bodyEn, titleNl, bodyNl, tag; };
static const int PUSH_QUEUE = 4;
static PushMsg pushQueue[PUSH_QUEUE];   // waiting messages, under pushMux (the oldest is dropped when full)
static int pushQueueN = 0;
static volatile bool pushHasPending = false;
static TaskHandle_t pushTaskHandle = nullptr;
static String pushLastResult;          // JSON of the last send, under pushMux
struct PushLock { PushLock() { xSemaphoreTake(pushMux, portMAX_DELAY); } ~PushLock() { xSemaphoreGive(pushMux); } };

static int pushRng(void*, unsigned char* out, size_t len) { esp_fill_random(out, len); return 0; }

static String b64url(const uint8_t* p, size_t n)
{
    size_t olen = 0;
    mbedtls_base64_encode(nullptr, 0, &olen, p, n);
    String s;
    char* b = (char*)malloc(olen + 1);
    if (!b) return s;
    mbedtls_base64_encode((unsigned char*)b, olen + 1, &olen, p, n);
    b[olen] = 0;
    s = b; free(b);
    s.replace("+", "-"); s.replace("/", "_");
    while (s.endsWith("=")) s.remove(s.length() - 1);
    return s;
}
static int b64urlDecode(String s, uint8_t* out, size_t max)
{
    s.replace("-", "+"); s.replace("_", "/");
    while (s.length() % 4) s += "=";
    size_t olen = 0;
    if (mbedtls_base64_decode(out, max, &olen, (const unsigned char*)s.c_str(), s.length())) return -1;
    return (int)olen;
}
static void hmac256(const uint8_t* key, size_t kl, const uint8_t* in, size_t il, uint8_t out[32])
{
    mbedtls_md_hmac(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), key, kl, in, il, out);
}

// ── Keys and devices (NVS "push") ────────────────────────────────────────────────────────────
static bool pushPublicFromPrivate()
{
    mbedtls_ecp_group g; mbedtls_mpi d; mbedtls_ecp_point q;
    mbedtls_ecp_group_init(&g); mbedtls_mpi_init(&d); mbedtls_ecp_point_init(&q);
    size_t ol = 0;
    bool ok = !mbedtls_ecp_group_load(&g, MBEDTLS_ECP_DP_SECP256R1) && !mbedtls_mpi_read_binary(&d, pushKey, 32)
              && !mbedtls_ecp_mul(&g, &q, &d, &g.G, pushRng, nullptr)
              && !mbedtls_ecp_point_write_binary(&g, &q, MBEDTLS_ECP_PF_UNCOMPRESSED, &ol, pushPub, sizeof(pushPub)) && ol == 65;
    mbedtls_ecp_group_free(&g); mbedtls_mpi_free(&d); mbedtls_ecp_point_free(&q);
    return ok;
}
static void pushLoad()
{
    Preferences p; p.begin("push", false);
    size_t n = p.getBytes("vapid", pushKey, 32);
    if (n != 32) {   // the first time: a new VAPID key (the browsers subscribe with its public half)
        mbedtls_ecp_group g; mbedtls_mpi d; mbedtls_ecp_point q;
        mbedtls_ecp_group_init(&g); mbedtls_mpi_init(&d); mbedtls_ecp_point_init(&q);
        if (!mbedtls_ecp_group_load(&g, MBEDTLS_ECP_DP_SECP256R1) && !mbedtls_ecp_gen_keypair(&g, &d, &q, pushRng, nullptr)
            && !mbedtls_mpi_write_binary(&d, pushKey, 32)) {
            p.putBytes("vapid", pushKey, 32);
            LOGI("push", "new VAPID key made");
            n = 32;
        }
        mbedtls_ecp_group_free(&g); mbedtls_mpi_free(&d); mbedtls_ecp_point_free(&q);
    }
    pushKeyOk = n == 32 && pushPublicFromPrivate();
    pushDevN = 0;
    for (int i = 0; i < PUSH_MAX; i++) {
        char k[4] = { 's', (char)('0' + i), 0 };
        String js = p.getString(k, "");
        if (!js.length()) continue;
        StaticJsonDocument<768> d;
        if (deserializeJson(d, js)) continue;
        PushDevice& v = pushDev[pushDevN++];
        v.endpoint = d["e"] | ""; v.p256dh = d["p"] | ""; v.auth = d["a"] | ""; v.name = d["n"] | ""; v.since = d["t"] | 0;
        v.events = d["m"] | pushEvDefault(); v.nl = strcmp(d["l"] | "nl", "en") != 0;
    }
    p.end();
}
static void pushSaveDevices()
{
    Preferences p; p.begin("push", false);
    for (int i = 0; i < PUSH_MAX; i++) {
        char k[4] = { 's', (char)('0' + i), 0 };
        if (i >= pushDevN) { p.remove(k); continue; }
        StaticJsonDocument<768> d;
        d["e"] = pushDev[i].endpoint; d["p"] = pushDev[i].p256dh; d["a"] = pushDev[i].auth; d["n"] = pushDev[i].name; d["t"] = pushDev[i].since;
        d["m"] = pushDev[i].events; d["l"] = pushDev[i].nl ? "nl" : "en";
        String js; serializeJson(d, js);
        p.putString(k, js);
    }
    p.end();
}
static String pushHost(const String& url)
{
    int a = url.indexOf("://"); if (a < 0) return "";
    int b = url.indexOf('/', a + 3);
    return url.substring(a + 3, b < 0 ? url.length() : b);
}

// ── One message to one device ────────────────────────────────────────────────────────────────
// RFC 8291 (aes128gcm): returns the body, or "" (err set)
struct PushBuf { uint8_t* p = nullptr; size_t n = 0; ~PushBuf() { free(p); } };
static bool pushEncrypt(const PushDevice& dv, const String& plain, PushBuf& body, String& err)
{
    uint8_t ua[65], auth[16];
    if (b64urlDecode(dv.p256dh, ua, sizeof(ua)) != 65 || b64urlDecode(dv.auth, auth, sizeof(auth)) != 16) { err = "bad subscription keys"; return false; }
    mbedtls_ecp_group g; mbedtls_mpi d, z; mbedtls_ecp_point q, uaQ;
    mbedtls_ecp_group_init(&g); mbedtls_mpi_init(&d); mbedtls_mpi_init(&z); mbedtls_ecp_point_init(&q); mbedtls_ecp_point_init(&uaQ);
    uint8_t as[65], ecdh[32]; size_t ol = 0;
    bool ok = !mbedtls_ecp_group_load(&g, MBEDTLS_ECP_DP_SECP256R1) && !mbedtls_ecp_gen_keypair(&g, &d, &q, pushRng, nullptr)
              && !mbedtls_ecp_point_write_binary(&g, &q, MBEDTLS_ECP_PF_UNCOMPRESSED, &ol, as, sizeof(as)) && ol == 65
              && !mbedtls_ecp_point_read_binary(&g, &uaQ, ua, 65)
              && !mbedtls_ecdh_compute_shared(&g, &z, &uaQ, &d, pushRng, nullptr) && !mbedtls_mpi_write_binary(&z, ecdh, 32);
    mbedtls_ecp_group_free(&g); mbedtls_mpi_free(&d); mbedtls_mpi_free(&z); mbedtls_ecp_point_free(&q); mbedtls_ecp_point_free(&uaQ);
    if (!ok) { err = "ECDH failed"; return false; }
    // IKM = HKDF(auth, ecdh, "WebPush: info" 0 ua as, 32)
    uint8_t prkKey[32], ikm[32], info[14 + 65 + 65 + 1];
    hmac256(auth, 16, ecdh, 32, prkKey);
    memcpy(info, "WebPush: info", 13); info[13] = 0; memcpy(info + 14, ua, 65); memcpy(info + 79, as, 65); info[144] = 1;
    hmac256(prkKey, 32, info, sizeof(info), ikm);
    // CEK and nonce from a random salt
    uint8_t salt[16], prk[32], t[32], cek[16], nonce[12];
    esp_fill_random(salt, 16);
    hmac256(salt, 16, ikm, 32, prk);
    static const char ce[] = "Content-Encoding: aes128gcm\0\1", cn[] = "Content-Encoding: nonce\0\1";
    hmac256(prk, 32, (const uint8_t*)ce, sizeof(ce) - 1, t); memcpy(cek, t, 16);
    hmac256(prk, 32, (const uint8_t*)cn, sizeof(cn) - 1, t); memcpy(nonce, t, 12);
    // one record: the text + 0x02 (last record, no padding), then the 16-byte tag
    size_t n = plain.length() + 1;
    uint8_t* in = (uint8_t*)malloc(n);
    body.n = 16 + 4 + 1 + 65 + n + 16;
    body.p = (uint8_t*)calloc(1, body.n);
    if (!in || !body.p) { free(in); err = "no memory"; return false; }
    memcpy(in, plain.c_str(), plain.length()); in[n - 1] = 2;
    uint8_t* b = body.p;
    memcpy(b, salt, 16); b[16] = 0; b[17] = 0; b[18] = 0x10; b[19] = 0;   // record size 4096
    b[20] = 65; memcpy(b + 21, as, 65);
    mbedtls_gcm_context gcm; mbedtls_gcm_init(&gcm);
    ok = !mbedtls_gcm_setkey(&gcm, MBEDTLS_CIPHER_ID_AES, cek, 128)
         && !mbedtls_gcm_crypt_and_tag(&gcm, MBEDTLS_GCM_ENCRYPT, n, nonce, 12, nullptr, 0, in, b + 86, 16, b + 86 + n);
    mbedtls_gcm_free(&gcm);
    free(in);
    if (!ok) err = "AES-GCM failed";
    return ok;
}
// VAPID (RFC 8292): "vapid t=<JWT>, k=<public key>"
static String pushVapid(const String& audience, String& err)
{
    String h = b64url((const uint8_t*)"{\"typ\":\"JWT\",\"alg\":\"ES256\"}", 27);
    char claims[256];
    snprintf(claims, sizeof(claims), "{\"aud\":\"%s\",\"exp\":%lu,\"sub\":\"%s\"}", audience.c_str(), (unsigned long)time(nullptr) + 12 * 3600, PUSH_SUB);
    String unsignedTok = h + "." + b64url((const uint8_t*)claims, strlen(claims));
    uint8_t hash[32], sig[64];
    mbedtls_md(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), (const uint8_t*)unsignedTok.c_str(), unsignedTok.length(), hash);
    mbedtls_ecp_group g; mbedtls_mpi d, r, s;
    mbedtls_ecp_group_init(&g); mbedtls_mpi_init(&d); mbedtls_mpi_init(&r); mbedtls_mpi_init(&s);
    bool ok = !mbedtls_ecp_group_load(&g, MBEDTLS_ECP_DP_SECP256R1) && !mbedtls_mpi_read_binary(&d, pushKey, 32)
              && !mbedtls_ecdsa_sign(&g, &r, &s, &d, hash, 32, pushRng, nullptr)
              && !mbedtls_mpi_write_binary(&r, sig, 32) && !mbedtls_mpi_write_binary(&s, sig + 32, 32);
    mbedtls_ecp_group_free(&g); mbedtls_mpi_free(&d); mbedtls_mpi_free(&r); mbedtls_mpi_free(&s);
    if (!ok) { err = "VAPID signature failed"; return ""; }
    return "vapid t=" + unsignedTok + "." + b64url(sig, 64) + ", k=" + b64url(pushPub, 65);
}
extern const uint8_t caBundle[] asm("_binary_certs_x509_crt_bundle_bin_start");
// 201 / 200 = delivered to the push service; 404 / 410 = the subscription is gone
static int pushPost(const PushDevice& dv, const PushMsg& m, String& err)
{
    StaticJsonDocument<768> d;
    d["title"] = dv.nl ? m.titleNl : m.titleEn; d["body"] = dv.nl ? m.bodyNl : m.bodyEn; d["tag"] = m.tag; d["url"] = "/";
    if (m.critical) d["critical"] = true;
    String plain; serializeJson(d, plain);
    PushBuf body;
    if (!pushEncrypt(dv, plain, body, err)) return -1;
    String host = pushHost(dv.endpoint);
    String auth = pushVapid("https://" + host, err);
    if (!auth.length()) return -1;
    WiFiClientSecure client;
    client.setCACertBundle(caBundle);
    client.setTimeout(10);
    HTTPClient http;
    http.setTimeout(10000);
    if (!http.begin(client, dv.endpoint)) { err = "bad endpoint"; return -1; }
    http.addHeader("TTL", "86400");
    http.addHeader("Urgency", m.critical ? "high" : "normal");
    http.addHeader("Content-Encoding", "aes128gcm");
    http.addHeader("Content-Type", "application/octet-stream");
    http.addHeader("Authorization", auth);
    // no Topic header: Apple refuses some values (400 BadWebPushTopic, e.g. "test-critical"); the
    // tag in the payload is enough for the service worker
    int code = http.POST(body.p, body.n);
    if (code < 0) err = http.errorToString(code);
    else if (code >= 300) { err = "HTTP " + String(code) + " " + http.getString().substring(0, 120); }
    http.end();
    return code;
}

// ── The task ─────────────────────────────────────────────────────────────────────────────────
static void pushTask(void*)
{
    {
        while (pushHasPending) {
            PushMsg m;
            { PushLock l; m = pushQueue[0]; for (int k = 1; k < pushQueueN; k++) pushQueue[k - 1] = pushQueue[k]; pushQueueN--; pushHasPending = pushQueueN > 0; }
            StaticJsonDocument<1024> r;
            r["at"] = (uint32_t)time(nullptr); r["title"] = m.titleEn;
            r["event"] = m.ev < PE_COUNT ? PUSH_EV[m.ev].id : "test"; r["critical"] = m.critical;
            JsonArray res = r.createNestedArray("devices");
            if (time(nullptr) < 1700000000) { r["error"] = "no clock yet (NTP): the push services need it"; }
            else if (!pushKeyOk) { r["error"] = "no VAPID key"; }
            else {
                // only one TLS connection fits: let the HTTPS server hand its buffers back (https.h)
                while (fwBusy) vTaskDelay(pdMS_TO_TICKS(500));
                pushBusy = true;
                for (int i = 0; i < 100 && (httpsSessionActive || httpsHoldsTls); i++) vTaskDelay(pdMS_TO_TICKS(100));
                int sent = 0;
                for (int i = 0; i < pushDevN; ) {
                    bool wants = m.only >= 0 ? i == m.only : (m.ev == PE_TEST || (pushDev[i].events & (1 << m.ev)));
                    if (!wants) { i++; continue; }
                    // a TLS connection takes ~40 KB, the receive buffer one block of ~17 KB: rather no
                    // message than a crash (a failed allocation aborts)
                    size_t freeB = ESP.getFreeHeap(), block = heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
                    if (freeB < PUSH_MIN_FREE || block < PUSH_MIN_BLOCK) {
                        char e[96];
                        snprintf(e, sizeof(e), "not enough memory (%u KB free, block %u KB): not sent", (unsigned)(freeB / 1024), (unsigned)(block / 1024));
                        r["error"] = e;
                        LOGW("push", "%s", e);
                        break;
                    }
                    PushDevice dv = pushDev[i];
                    String err;
                    uint32_t t0 = millis();
                    int code = pushPost(dv, m, err);
                    JsonObject o = res.createNestedObject();
                    o["name"] = dv.name; o["service"] = pushHost(dv.endpoint); o["http"] = code; o["ms"] = millis() - t0;
                    if (err.length()) o["error"] = err;
                    if (code == 404 || code == 410) {   // unsubscribed / expired: forget it
                        LOGW("push", "%s (%s) is no longer subscribed - removed", dv.name.c_str(), pushHost(dv.endpoint).c_str());
                        { PushLock l; for (int k = i; k < pushDevN - 1; k++) pushDev[k] = pushDev[k + 1]; pushDevN--; }
                        pushSaveDevices();
                        o["removed"] = true;
                        continue;
                    }
                    if (code >= 200 && code < 300) sent++;
                    else LOGW("push", "to %s (%s) failed: %s", dv.name.c_str(), pushHost(dv.endpoint).c_str(), err.c_str());
                    i++;
                }
                pushBusy = false;
                r["sent"] = sent;
                LOGI("push", "'%s' sent to %d of %d device(s)", m.titleEn.c_str(), sent, (int)res.size());
            }
            String out; serializeJson(r, out);
            PushLock l; pushLastResult = out;
        }
    }
    {   // a message queued meanwhile starts a new task; the lock is released before the task ends
        PushLock l;   // (a task deleted while holding it would block GET /api/push for ever)
        pushTaskHandle = nullptr;
        if (pushHasPending && xTaskCreatePinnedToCore(pushTask, "push", 12288, nullptr, 1, &pushTaskHandle, 1) != pdPASS) {
            pushTaskHandle = nullptr; pushHasPending = false;
        }
    }
    vTaskDelete(nullptr);
}
// Queue a message (at most PUSH_QUEUE waiting; the oldest goes when full)
static void pushQueueMsg(const PushMsg& m)
{
    if (!pushMux || !pushDevN) return;
    PushLock l;
    if (pushQueueN == PUSH_QUEUE) { for (int k = 1; k < PUSH_QUEUE; k++) pushQueue[k - 1] = pushQueue[k]; pushQueueN--; }
    pushQueue[pushQueueN++] = m; pushHasPending = true;
    // 12 KB: the TLS handshake (mbedtls) and the P-256 maths; only while there is something to send
    if (!pushTaskHandle && xTaskCreatePinnedToCore(pushTask, "push", 12288, nullptr, 1, &pushTaskHandle, 1) != pdPASS) {
        pushTaskHandle = nullptr; pushHasPending = false;
        LOGE("push", "no memory for the sending task");
    }
}
// ── The events (from the cached stove values, every second from loop()) ──────────────────────
// A condition must hold for its hold time before it is reported (no message for a blip), and be
// gone for 60 s before it can be reported again. Conditions already there at the start of the
// controller are not reported (no messages after every restart), except the critical ones.
static void pushEv(uint8_t ev, const String& en, const String& nl, const String& bodyEn, const String& bodyNl)
{
    PushMsg m;
    // a tag of its own: with the same tag iOS would replace an earlier message without a banner
    m.ev = ev; m.critical = PUSH_EV[ev].critical; m.tag = String(PUSH_EV[ev].id) + String(millis());
    m.titleEn = (m.critical ? "\u2757 " : "") + en; m.titleNl = (m.critical ? "\u2757 " : "") + nl;
    m.bodyEn = bodyEn; m.bodyNl = bodyNl;
    LOGI("push", "event %s: %s", PUSH_EV[ev].id, bodyEn.c_str());
    pushQueueMsg(m);
}
static void pushLoop()
{
    static uint32_t last = 0, startAt = 0;
    static uint32_t since[PE_COUNT] = {}, goneAt[PE_COUNT] = {};
    static bool reported[PE_COUNT] = {}, primed = false;
    static int lastErr = 0, lastOn = -1;
    static uint32_t onSince = 0;
    uint32_t now = millis();
    if (now - last < 1000) return;
    last = now;
    if (!startAt) startAt = now;
    bool linkDown = stove.linkDown || (lastFastStatesAt && stoveState == UNKNOWN);
    bool data = lastFastStatesAt && stoveState != UNKNOWN;
    bool cond[PE_COUNT] = {};
    cond[PE_LINK]        = lastFastStatesAt && linkDown;
    // An error that comes up while the stove is off (state 0) is only a warning: it can be started
    // again (08/12/2026: E1 sent again after every restart, the stove off). One that came while it
    // ran stays until it clears.
    static bool errWas = false;
    cond[PE_ERROR]       = data && (stoveState >= ALARM || (confirmedCurrentError > 0 && (stoveState != 0 || errWas)));
    if (data) errWas = cond[PE_ERROR];
    cond[PE_PELLETS_OUT] = data && lastSlowStatesAt && pelletsEmptyOff();
    cond[PE_REMOTE]      = data && remoteSensorNotUsed();
    cond[PE_PELLETS_LOW] = data && !cond[PE_PELLETS_OUT] && ((pc::reserveSensorLow(cachedPelletSensor) && !pc::reserveRefilling(cachedPelletSensor)) || cachedLowPallet);
    cond[PE_COUNTDOWN]   = data && cachedCurrentError > 0 && !confirmedCurrentError && stoveState < ALARM && stoveState != 0;   // off: no countdown
    static const uint16_t HOLD_S[PE_COUNT] = { 5, 10, 120, 60, 30, 5, 0 };
    // the first 3 minutes: what is already there counts as known (only the critical ones are sent)
    if (!primed && now - startAt > 180000UL) primed = true;
    for (int e = 0; e < PE_COUNT; e++) {
        if (e == PE_ONOFF) continue;
        if (cond[e]) {
            goneAt[e] = 0;
            if (!since[e]) since[e] = now;
            if (!reported[e] && now - since[e] >= HOLD_S[e] * 1000UL) {
                reported[e] = true;
                if (!primed && !PUSH_EV[e].critical) continue;
                switch (e) {
                case PE_ERROR: {
                    lastErr = confirmedCurrentError;
                    String sEn = pc::stoveStateName(stoveState), sNl = pc::stoveStateNameNl(stoveState);
                    pushEv(e, "Stove error", "Fout van de kachel", loxErrorText(false) + (stoveState >= ALARM ? " (" + sEn + ")" : String("")),
                           loxErrorText(true) + (stoveState >= ALARM ? " (" + sNl + ")" : String("")));
                    break; }
                case PE_PELLETS_OUT:
                    pushEv(e, "Pellets used up", "Pellets op", "The stove switched itself off at the end of the pellet reserve: refill the hopper.",
                           "De kachel heeft zichzelf uitgezet op het einde van de pelletreserve: vul de voorraadbak bij."); break;
                case PE_LINK:
                    pushEv(e, "No connection with the stove", "Geen verbinding met de kachel",
                           "The controller has had no answer from the stove for 2 min (cable, the stove's power?).",
                           "De controller krijgt al 2 min geen antwoord van de kachel (kabel, stroom van de kachel?)."); break;
                case PE_REMOTE:
                    pushEv(e, "Remote control not heard", "Afstandsbediening niet gehoord", remoteSensorWarningText(false), remoteSensorWarningText(true)); break;
                case PE_PELLETS_LOW:
                    pushEv(e, "Pellets running low", "Pellets bijna op", "The pellet reserve has started: refill the hopper soon.",
                           "De pelletreserve is begonnen: vul de voorraadbak binnenkort bij."); break;
                case PE_COUNTDOWN: {
                    String c = getErrorCode(cachedCurrentError);
                    pushEv(e, "Error counting down", "Fout telt af", c + " " + pc::errorDesc(cachedCurrentError) + ": the stove acts on it in about a minute.",
                           c + " " + pc::errorDescNl(cachedCurrentError) + ": de kachel reageert erop binnen ongeveer een minuut."); break; }
                }
            } else if (e == PE_ERROR && reported[e] && confirmedCurrentError > 0 && confirmedCurrentError != lastErr) {
                lastErr = confirmedCurrentError;   // another error while in error: report it too
                pushEv(e, "Stove error", "Fout van de kachel", loxErrorText(false), loxErrorText(true));
            }
        } else {
            since[e] = 0;
            if (reported[e]) { if (!goneAt[e]) goneAt[e] = now; else if (now - goneAt[e] > 60000UL) { reported[e] = false; goneAt[e] = 0; } }
        }
    }
    // on / off: a switch that holds 30 s (not the first value after the start)
    if (data) {
        int on = pc::stoveStateIsOn(stoveState) ? 1 : 0;
        if (lastOn < 0) { lastOn = on; onSince = 0; }
        else if (on != lastOn) {
            if (!onSince) onSince = now;
            else if (now - onSince > 30000UL) {
                lastOn = on; onSince = 0;
                pushEv(PE_ONOFF, on ? "Stove on" : "Stove off", on ? "Kachel aan" : "Kachel uit",
                       String("State: ") + pc::stoveStateName(stoveState), String("Toestand: ") + pc::stoveStateNameNl(stoveState));
            }
        } else onSince = 0;
    }
}

void pushSetup()
{
    pushMux = xSemaphoreCreateMutex();
    pushLoad();
    LOGI("push", "%d device(s) subscribed", pushDevN);
}

// ── Routes ───────────────────────────────────────────────────────────────────────────────────
static void pushSendState(int code, const char* result = nullptr)
{
    DynamicJsonDocument d(4096);
    if (result) d["result"] = result;
    d["publicKey"] = pushKeyOk ? b64url(pushPub, 65) : "";
    JsonArray ev = d.createNestedArray("events");
    for (int i = 0; i < PE_COUNT; i++) {
        JsonObject o = ev.createNestedObject();
        o["id"] = PUSH_EV[i].id; o["critical"] = PUSH_EV[i].critical; o["default"] = PUSH_EV[i].def; o["en"] = PUSH_EV[i].en; o["nl"] = PUSH_EV[i].nl;
    }
    JsonArray a = d.createNestedArray("devices");
    {
        PushLock l;
        for (int i = 0; i < pushDevN; i++) {
            JsonObject o = a.createNestedObject();
            o["id"] = i; o["name"] = pushDev[i].name; o["service"] = pushHost(pushDev[i].endpoint); o["since"] = pushDev[i].since;
            o["endpointEnd"] = pushDev[i].endpoint.substring(pushDev[i].endpoint.length() > 12 ? pushDev[i].endpoint.length() - 12 : 0);
            o["lang"] = pushDev[i].nl ? "nl" : "en";
            JsonArray e = o.createNestedArray("events");
            for (int k = 0; k < PE_COUNT; k++) if (pushDev[i].events & (1 << k)) e.add(PUSH_EV[k].id);
        }
        if (pushLastResult.length()) { StaticJsonDocument<1024> r; if (!deserializeJson(r, pushLastResult)) d["last"] = r; }
    }
    d["busy"] = pushHasPending || pushBusy;
    String out; serializeJson(d, out);
    wm.server->send(code, "application/json; charset=utf-8", out);
}
void handleRoutePush()
{
    if (wm.server->method() != HTTP_GET) { wm.server->send(405); return; }
    pushSendState(200);
}
void handleRoutePushSubscribe()
{
    StaticJsonDocument<1536> d;
    if (deserializeJson(d, wm.server->arg("plain"))) { wm.server->send(400, "application/json; charset=utf-8", "{\"result\":\"failed - expected JSON {subscription, name}\"}"); return; }
    JsonObject s = d["subscription"];
    String e = s["endpoint"] | "", p = s["keys"]["p256dh"] | "", a = s["keys"]["auth"] | "", name = d["name"] | "";
    bool hasEv = d["events"].is<JsonArray>();
    uint16_t evMask = 0;
    if (hasEv) for (JsonVariant v : d["events"].as<JsonArray>()) { int k = pushEvIndex(v.as<String>()); if (k >= 0) evMask |= 1 << k; }
    String lang = d["lang"] | "";
    uint8_t tmp[65];
    if (!e.startsWith("https://") || e.length() > 500 || b64urlDecode(p, tmp, sizeof(tmp)) != 65 || b64urlDecode(a, tmp, sizeof(tmp)) != 16) {
        wm.server->send(400, "application/json; charset=utf-8", "{\"result\":\"failed - not a push subscription (endpoint, keys.p256dh, keys.auth)\"}"); return;
    }
    name = name.substring(0, 40);
    {
        PushLock l;
        int i = 0;
        while (i < pushDevN && pushDev[i].endpoint != e) i++;
        bool fresh = i == pushDevN;
        if (fresh) {
            if (pushDevN == PUSH_MAX) { for (int k = 0; k < PUSH_MAX - 1; k++) pushDev[k] = pushDev[k + 1]; pushDevN--; i = pushDevN; }   // the oldest makes room
            pushDevN++;
            pushDev[i].events = pushEvDefault(); pushDev[i].nl = true;
        }
        if (hasEv) pushDev[i].events = evMask;
        if (lang.length()) pushDev[i].nl = lang != "en";
        pushDev[i].endpoint = e; pushDev[i].p256dh = p; pushDev[i].auth = a; pushDev[i].name = name.length() ? name : String("device");
        pushDev[i].since = (uint32_t)time(nullptr);
    }
    pushSaveDevices();
    LOGI("push", "%s subscribed (%s) by %s", name.c_str(), pushHost(e).c_str(), clientIp().c_str());
    pushSendState(200, "success");
}
// POST /api/push/device?id=<n> | endpoint=<..> & events=<id,id> & lang=nl|en & name=..
void handleRoutePushDevice()
{
    String e = wm.server->arg("endpoint");
    int id = wm.server->hasArg("id") ? wm.server->arg("id").toInt() : -1;
    String err;
    {
        PushLock l;
        int i = 0;
        while (i < pushDevN && !((e.length() && pushDev[i].endpoint == e) || i == id)) i++;
        if (i == pushDevN) err = "not subscribed";
        else {
            if (wm.server->hasArg("events")) {
                uint16_t m = 0; String list = wm.server->arg("events") + ",";
                for (int a = 0, b; (b = list.indexOf(',', a)) >= 0; a = b + 1) {
                    String one = list.substring(a, b); one.trim();
                    if (!one.length()) continue;
                    int k = pushEvIndex(one);
                    if (k < 0) { err = "unknown event " + one; break; }
                    m |= 1 << k;
                }
                if (!err.length()) pushDev[i].events = m;
            }
            if (!err.length() && wm.server->hasArg("lang")) pushDev[i].nl = wm.server->arg("lang") != "en";
            if (!err.length() && wm.server->hasArg("name") && wm.server->arg("name").length()) pushDev[i].name = wm.server->arg("name").substring(0, 40);
        }
    }
    if (err.length()) { pushSendState(err == "not subscribed" ? 404 : 400, ("failed - " + err).c_str()); return; }
    pushSaveDevices();
    LOGI("push", "device settings changed (%s)", clientIp().c_str());
    pushSendState(200, "success");
}

void handleRoutePushUnsubscribe()
{
    String e = wm.server->arg("endpoint");
    int id = wm.server->hasArg("id") ? wm.server->arg("id").toInt() : -1;
    bool found = false;
    {
        PushLock l;
        for (int i = 0; i < pushDevN; i++) {
            if ((e.length() && pushDev[i].endpoint == e) || i == id) {
                for (int k = i; k < pushDevN - 1; k++) pushDev[k] = pushDev[k + 1];
                pushDevN--; found = true; break;
            }
        }
    }
    if (found) { pushSaveDevices(); LOGI("push", "a device unsubscribed (%s)", clientIp().c_str()); }
    pushSendState(found ? 200 : 404, found ? "success" : "failed - not subscribed");
}
void handleRoutePushTest()
{
    if (!pushDevN) { pushSendState(409, "failed - no device subscribed: switch the notifications on in the web app first"); return; }
    PushMsg m;
    m.critical = pc::parseOnOff(wm.server->arg("critical").c_str()) == 1;
    m.only = wm.server->hasArg("id") ? wm.server->arg("id").toInt() : -1;
    if (m.only >= pushDevN) { pushSendState(404, "failed - no such device"); return; }
    // a new tag every time: iOS replaces a notification with the same tag silently (no banner, no
    // sound), so a second test would look like nothing happened
    m.tag = String(m.critical ? "testc" : "test") + String(millis());
    m.titleEn = m.critical ? "\u2757 OpenPelletBridge (critical)" : "OpenPelletBridge";
    m.titleNl = m.critical ? "\u2757 OpenPelletBridge (kritisch)" : "OpenPelletBridge";
    m.bodyEn = m.critical ? "Test of a critical notification: it stays until you tap it away (Android / Chrome)." : "Test: push notifications work.";
    m.bodyNl = m.critical ? "Test van een kritische melding: ze blijft staan tot je ze wegtikt (Android / Chrome)." : "Test: de pushmeldingen werken.";
    pushQueueMsg(m);
    pushSendState(202, "started");
}
// The service worker: shows the message, a tap opens (or focuses) the web app
static const char PUSH_SW[] PROGMEM = R"JS(self.addEventListener("install", () => self.skipWaiting());
self.addEventListener("activate", e => e.waitUntil(self.clients.claim()));
self.addEventListener("push", e => {
  let d = {};
  try { d = e.data ? e.data.json() : {}; } catch (_) { d = { body: e.data ? e.data.text() : "" }; }
  const crit = !!d.critical;
  e.waitUntil(self.registration.showNotification(d.title || "OpenPelletBridge",
    { body: d.body || "", tag: d.tag || undefined, renotify: !!d.tag, requireInteraction: crit,
      vibrate: crit ? [300, 100, 300, 100, 600] : [150], icon: "/icon-180.png", badge: "/icon-180.png", data: { url: d.url || "/" } }));
});
self.addEventListener("notificationclick", e => {
  e.notification.close();
  const url = (e.notification.data && e.notification.data.url) || "/";
  e.waitUntil(self.clients.matchAll({ type: "window", includeUncontrolled: true }).then(ws => {
    for (const w of ws) if ("focus" in w) return w.focus();
    return self.clients.openWindow(url);
  }));
});
)JS";
void handleRouteServiceWorker()
{
    wm.server->sendHeader("Cache-Control", "no-cache");
    wm.server->sendHeader("Service-Worker-Allowed", "/");
    wm.server->send_P(200, "application/javascript; charset=utf-8", PUSH_SW);
}
