#include "Stove.h"
#include "pelletcore.h"   // pc::busCheck: echo / answer classification

#define SERIAL_MODE SERIAL_8N2 // 8 data bits, parity none, 2 stop bits

// Bus debug buffer: written by whoever holds the bus (sensor task, loop), read and cleared by the
// telnet menu (loop task) - always under dbgMutex (a reallocation while another task reads it
// corrupted the heap). Only through Stove::debugText() / debugClear().
static String stoveDebugBuffer;
static SemaphoreHandle_t dbgMutex = nullptr;
static portMUX_TYPE dbgInitMux = portMUX_INITIALIZER_UNLOCKED;
static SemaphoreHandle_t dbgLock()
{
    if (!dbgMutex) {   // created on first use (also before the scheduler runs)
        SemaphoreHandle_t m = xSemaphoreCreateMutex();
        portENTER_CRITICAL(&dbgInitMux);
        if (!dbgMutex) { dbgMutex = m; m = nullptr; }
        portEXIT_CRITICAL(&dbgInitMux);
        if (m) vSemaphoreDelete(m);
    }
    return dbgMutex;
}
struct DbgGuard {
    SemaphoreHandle_t m;
    DbgGuard() : m(dbgLock()) { if (m) xSemaphoreTake(m, portMAX_DELAY); }
    ~DbgGuard() { if (m) xSemaphoreGive(m); }
};
String Stove::debugText() { DbgGuard g; return stoveDebugBuffer; }
void   Stove::debugClear() { DbgGuard g; stoveDebugBuffer = ""; }

static void appendDebugLog(const String& line)
{
    // error = failed for good (all attempts); a failed attempt that is retried is not an error
    if (Stove::logger) Stove::logger(line.indexOf("FAILED") >= 0, line.c_str());
    else Serial.println(line);
    // Capped at ~3 KB, without new allocations once reserved: trimmed in place (remove), a line
    // that does not fit when memory is short is dropped. Was substring + move: with the heap
    // exhausted the move of a failed String crashed the SensorTask (30/11/2026).
    static const unsigned CAP = 3000;
    DbgGuard g;
    if (stoveDebugBuffer.length() + line.length() + 1 > CAP) {
        int cut = stoveDebugBuffer.indexOf('\n', stoveDebugBuffer.length() > 2000 ? stoveDebugBuffer.length() - 2000 : 0);
        if (cut >= 0) stoveDebugBuffer.remove(0, cut + 1); else stoveDebugBuffer.remove(0);
    }
    if (line.length() + 1 > CAP) return;
    stoveDebugBuffer.reserve(CAP + 1);   // no-op once it has the room
    if (stoveDebugBuffer.concat(line)) stoveDebugBuffer.concat('\n');
}

StoveMonitorFn Stove::monitor = nullptr;
StoveLogFn     Stove::logger  = nullptr;
StoveWriteFn   Stove::writeHook = nullptr;
StoveSkipFn    Stove::skipHook  = nullptr;
void         (*Stove::beforeTx)() = nullptr;

Stove::Stove(int uart_nr, int8_t rxPin, int8_t txPin, bool invert)
{
    StoveSerial = new HardwareSerial(uart_nr);
    StoveSerial->begin(1200, SERIAL_MODE, rxPin, txPin, invert, 256);
}

void Stove::setDebug(bool enabled)  { _debugEnabled = enabled; }
bool Stove::isDebugEnabled() const  { return _debugEnabled; }

void Stove::debugLog(const char* msg) { appendDebugLog(String(msg)); }

// ─────────────────────────────────────────────────────────────────
// LOW LEVEL TRANSACTION
// ─────────────────────────────────────────────────────────────────
//
// The Micronova bus is single wire: everything we transmit is echoed back on
// RX, followed by the stove's 2 byte reply. At 1200 baud 8N2 one byte takes
// 11 bits = ~9.2 ms on the wire, so a read frame (2 echo + 2 reply) needs
// ~37 ms and a write frame (4 echo + 2 reply) ~55 ms, plus the stove's
// reaction time. The timeout is therefore derived from the frame length
// instead of a fixed value.

static const uint32_t BYTE_TIME_US      = 11UL * 1000000UL / 1200UL; // ~9167 µs
static const uint32_t STOVE_LATENCY_MS  = 60;   // margin for the stove to start answering
static const uint8_t  MAX_ATTEMPTS      = 3;
static const uint32_t RETRY_DELAY_MS    = 40;   // let the bus go idle before retrying

void Stove::drainRx()
{
    StoveSerial->flush(true);                // wait until our TX is on the wire
    while (StoveSerial->available()) StoveSerial->read();  // drop stale / late bytes
}

// Send `tx`, then wait for txLen echo bytes + replyLen reply bytes.
// Returns the number of bytes received (== txLen + replyLen on success).
int Stove::transact(const byte* tx, size_t txLen, byte* rx, size_t rxLen)
{
    drainRx();
    uint32_t timeoutMs = (rxLen * BYTE_TIME_US) / 1000UL + STOVE_LATENCY_MS;
    StoveSerial->setTimeout(timeoutMs);
    StoveSerial->write(tx, txLen);
    int received = StoveSerial->readBytes(rx, rxLen);
    esp_task_wdt_reset();
    return received;
}

// ─────────────────────────────────────────────────────────────────
// READ
// ─────────────────────────────────────────────────────────────────

// Link state: a transaction that failed after all attempts counts; LINK_DOWN_AFTER
// in a row and the link is down. Any answer brings it up again.
void Stove::linkResult(bool ok)
{
    if (ok) { failedInRow = 0; linkDown = false; lastFail = 0; return; }
    if (failedInRow < 255) failedInRow++;
    if (failedInRow >= LINK_DOWN_AFTER) linkDown = true;
}

// Why did an attempt fail? The bus is one wire: the controller always hears its
// own bytes back (echo), also when the stove does not answer. No (correct) echo
// means the bus itself is not connected (cable / interface), not a stove timeout.
static uint8_t failReason(char* out, size_t sz, const byte* tx, size_t txLen, const byte* rx, int received, size_t full)
{
    int n = received < 0 ? 0 : received;
    pc::BusResult r = pc::busCheck(tx, txLen, rx, received, full);
    switch (r) {
        case pc::BUS_NO_ECHO: snprintf(out, sz, "nothing received, no echo of TX: bus not connected (cable / interface?)"); break;
        case pc::BUS_ECHO_WRONG: {
            char got[24] = ""; for (int i = 0; i < n && i < 6; i++) snprintf(got + strlen(got), sizeof(got) - strlen(got), "%s%02X", i ? " " : "", rx[i]);
            snprintf(out, sz, "no echo of TX (received %s): bus not connected or line stuck (cable / interface?)", got);
            break;
        }
        case pc::BUS_ECHO_SHORT: snprintf(out, sz, "echo incomplete (%d of %u bytes): bus not connected (cable / interface?)", n, (unsigned)txLen); break;
        case pc::BUS_NO_ANSWER: snprintf(out, sz, "echo OK, the stove did not answer (%d of %u bytes)", n, (unsigned)full); break;
        default: r = pc::BUS_BAD_ANSWER; snprintf(out, sz, "echo OK, answer with a wrong checksum (noise on the line?)"); break;
    }
    return r;
}

Stove::SelfTest Stove::selfTest(byte address)
{
    SelfTest t = {};
    t.tx[0] = 0x00; t.tx[1] = address; t.value = -1;
    if (beforeTx) beforeTx();
    drainRx();
    StoveSerial->setTimeout((sizeof(t.rx) * BYTE_TIME_US) / 1000UL + STOVE_LATENCY_MS);
    uint32_t t0 = millis();
    StoveSerial->write(t.tx, sizeof(t.tx));
    t.received = StoveSerial->readBytes(t.rx, sizeof(t.tx));          // the echo first, timed
    t.echoMs = millis() - t0;
    if (t.received == (int)sizeof(t.tx)) t.received += StoveSerial->readBytes(t.rx + 2, sizeof(t.rx) - 2);
    t.totalMs = millis() - t0;
    esp_task_wdt_reset();
    t.result = pc::busCheck(t.tx, sizeof(t.tx), t.rx, t.received, sizeof(t.rx));
    if (t.result == pc::BUS_OK) {
        if ((byte)(t.rx[2] - t.rx[3] - 0x00) == address) t.value = t.rx[3];
        else t.result = pc::BUS_BAD_ANSWER;
    }
    char buf[120];
    snprintf(buf, sizeof(buf), "SELFTEST RAM 0x%02X: %s, %d of 4 bytes, echo after %lu ms", address, pc::busResultName((pc::BusResult)t.result),
             t.received, (unsigned long)t.echoMs);
    appendDebugLog(buf);
    delay(10);
    return t;
}

int Stove::read(byte type, byte address)
{
    if (linkDown) { skipped++; return -1; }
    if (beforeTx) beforeTx();
    return readTx(type, address);
}

int Stove::probe(byte type, byte address)
{
    if (beforeTx) beforeTx();
    return readTx(type, address);
}

int Stove::readTx(byte type, byte address)
{
    const byte message[2] = {type, address};
    char buf[160];
    char lastWhy[96] = "";
    transactions++;

    for (uint8_t attempt = 1; attempt <= MAX_ATTEMPTS; attempt++)
    {
        if (attempt > 1) { retries++; delay(RETRY_DELAY_MS); }
        esp_task_wdt_reset();

        if (_debugEnabled) {
            snprintf(buf, sizeof(buf), "READ  TX: { 0x%02X, 0x%02X }  attempt %u", type, address, attempt);
            appendDebugLog(buf);
        }

        byte rx[4] = {0};
        int received = transact(message, sizeof(message), rx, sizeof(rx));
        if (received != (int)sizeof(rx)) {
            char why[96];
            lastFail = failReason(why, sizeof(why), message, sizeof(message), rx, received, sizeof(rx));
            snprintf(buf, sizeof(buf), "READ  ERR: %s 0x%02X attempt %u/%u: %s", type == 0x20 ? "EEPROM" : "RAM", address, attempt, MAX_ATTEMPTS, why);
            appendDebugLog(buf);
            strncpy(lastWhy, why, sizeof(lastWhy) - 1);
            if (monitor) monitor(false, type, address, 0, false, attempt, MAX_ATTEMPTS, message, sizeof(message), rx, received > 0 ? (uint8_t)received : 0);
            continue;
        }
        // Echo is informational only; the checksum below is the real validation.
        if (_debugEnabled && (rx[0] != message[0] || rx[1] != message[1])) {
            snprintf(buf, sizeof(buf), "READ  WARN: echo differs { 0x%02X, 0x%02X }", rx[0], rx[1]);
            appendDebugLog(buf);
        }

        byte checksum        = rx[2];
        byte val             = rx[3];
        byte address_derived = checksum - val - type;

        if (_debugEnabled) {
            snprintf(buf, sizeof(buf), "READ  RX: resp={ 0x%02X, 0x%02X } val=0x%02X addr_derived=0x%02X",
                     checksum, val, val, address_derived);
            appendDebugLog(buf);
        }

        if (address_derived == address) {
            if (_debugEnabled) {
                snprintf(buf, sizeof(buf), "READ  OK: val=0x%02X (%d)", val, val);
                appendDebugLog(buf);
            }
            if (monitor) monitor(false, type, address, val, true, attempt, MAX_ATTEMPTS, message, sizeof(message), rx, sizeof(rx));
            linkResult(true);
            delay(10);
            return val;
        }

        {
            char why[96];
            lastFail = failReason(why, sizeof(why), message, sizeof(message), rx, received, sizeof(rx));
            snprintf(buf, sizeof(buf), "READ  ERR: %s 0x%02X attempt %u/%u: %s", type == 0x20 ? "EEPROM" : "RAM", address, attempt, MAX_ATTEMPTS, why);
            appendDebugLog(buf);
            strncpy(lastWhy, why, sizeof(lastWhy) - 1);
        }
        if (monitor) monitor(false, type, address, val, false, attempt, MAX_ATTEMPTS, message, sizeof(message), rx, sizeof(rx));
    }

    readErrors++;
    linkResult(false);
    snprintf(buf, sizeof(buf), "READ FAILED: %s 0x%02X after %u attempts - %s",
             type == 0x20 ? "EEPROM" : "RAM", address, MAX_ATTEMPTS, lastWhy);
    appendDebugLog(buf);
    return -1;
}

// ─────────────────────────────────────────────────────────────────
// WRITE
// ─────────────────────────────────────────────────────────────────
// Writes are idempotent (same value to the same address), so retrying is safe.

bool Stove::write(byte type, byte address, byte value)
{
    if (linkDown) { skipped++; return false; }
    lastBefore = read(type, address);
    if (type == 0x20 && lastBefore == value) {   // EEPROM already holds it: no write
        writesUnchanged++;
        if (skipHook) skipHook(type, address, value);
        return true;
    }
    if (beforeTx) beforeTx();
    const byte writeByte     = 0x80;
    uint8_t checksum_calc    = (writeByte + type + address + value) & 0xFF;
    const byte message[4]    = {(byte)(writeByte + type), address, value, checksum_calc};
    char buf[160];
    char lastWhy[96] = "";
    transactions++;

    for (uint8_t attempt = 1; attempt <= MAX_ATTEMPTS; attempt++)
    {
        if (attempt > 1) { retries++; delay(RETRY_DELAY_MS); }
        esp_task_wdt_reset();

        if (_debugEnabled) {
            snprintf(buf, sizeof(buf), "WRITE TX: { 0x%02X, 0x%02X, 0x%02X, 0x%02X }  attempt %u",
                     message[0], message[1], message[2], message[3], attempt);
            appendDebugLog(buf);
        }

        byte rx[6] = {0};
        int received = transact(message, sizeof(message), rx, sizeof(rx));
        if (received != (int)sizeof(rx)) {
            char why[96];
            lastFail = failReason(why, sizeof(why), message, sizeof(message), rx, received, sizeof(rx));
            snprintf(buf, sizeof(buf), "WRITE ERR: %s 0x%02X = %u attempt %u/%u: %s", type == 0x20 ? "EEPROM" : "RAM", address, value, attempt, MAX_ATTEMPTS, why);
            appendDebugLog(buf);
            strncpy(lastWhy, why, sizeof(lastWhy) - 1);
            if (monitor) monitor(true, type, address, value, false, attempt, MAX_ATTEMPTS, message, sizeof(message), rx, received > 0 ? (uint8_t)received : 0);
            continue;
        }
        // Echo is informational only; the address/value in the reply is the real validation.
        if (_debugEnabled && memcmp(rx, message, sizeof(message)) != 0)
            appendDebugLog("WRITE WARN: echo differs from transmitted frame");

        byte checksum_resp   = rx[4];
        byte value_resp      = rx[5];
        uint8_t address_resp = (checksum_resp - writeByte - type - value_resp) & 0xFF;

        if (_debugEnabled) {
            snprintf(buf, sizeof(buf), "WRITE RX: resp={ 0x%02X, 0x%02X } val_resp=0x%02X addr_resp=0x%02X",
                     checksum_resp, value_resp, value_resp, address_resp);
            appendDebugLog(buf);
        }

        if (address_resp == address && value_resp == value) {
            if (_debugEnabled) appendDebugLog("WRITE OK: [SUCCESS]");
            if (monitor) monitor(true, type, address, value, true, attempt, MAX_ATTEMPTS, message, sizeof(message), rx, sizeof(rx));
            if (writeHook) writeHook(type, address, value, true);
            linkResult(true);
            return true;
        }

        snprintf(buf, sizeof(buf), "WRITE ERR: %s 0x%02X = %u attempt %u/%u: the stove confirmed address 0x%02X value %u",
                 type == 0x20 ? "EEPROM" : "RAM", address, value, attempt, MAX_ATTEMPTS, address_resp, value_resp);
        appendDebugLog(buf);
        snprintf(lastWhy, sizeof(lastWhy), "the stove confirmed another address / value");
        lastFail = pc::BUS_BAD_ANSWER;
        if (monitor) monitor(true, type, address, value, false, attempt, MAX_ATTEMPTS, message, sizeof(message), rx, sizeof(rx));
    }

    writeErrors++;
    linkResult(false);
    snprintf(buf, sizeof(buf), "WRITE FAILED: %s 0x%02X = %u not confirmed after %u attempts - %s",
             type == 0x20 ? "EEPROM" : "RAM", address, value, MAX_ATTEMPTS, lastWhy);
    appendDebugLog(buf);
    if (writeHook) writeHook(type, address, value, false);
    return false;
}
