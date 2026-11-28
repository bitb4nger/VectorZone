// LINK TEST: a walk-around tester for the CHGame + E220-900T22D LoRa link.
//
// Flash it on two (up to four) CHGames with radios. Each one beacons a small
// probe packet and shows, live, everything about the link to each other unit:
// packets per second, loss, gaps and dropouts, RSSI and the noise floor, round
// trip time, how well the OTHER unit hears YOU, and the radio driver's own
// error counters. An event log keeps a record of every dropout.
//
// Same wiring as Vector Zone (see Link.h). Link.h / Link.cpp in this folder
// are copies of the game's radio driver: keep them in step.
//
// Buttons
//   LEFT / RIGHT   page: LIVE, GRAPH, RADIO, LOG, SETUP
//   UP / DOWN      pick the peer (LIVE, GRAPH) or the setting (SETUP)
//   A              SETUP: change the setting
//   B              re-initialise the radio now (logged)
//   START          clear all stats and the log
//
// Radio settings (power, LBT, RSSI) are written to the module when you leave
// SETUP. They're saved in the module, but Vector Zone checks the settings at
// LINK BATTLE and puts its own back, so nothing needs undoing afterwards.
#include <CHGame.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "Link.h"

// ---------------------------------------------------------------- palette
enum : uint8_t {
    C_K, C_DIM, C_GRID, C_TXT, C_WHITE, C_GREEN, C_YEL, C_ORG,
    C_RED, C_CYAN, C_PINK, C_BLUE, C_DKGRN, C_DKRED, C_HEAD, C_SEL
};
static const uint16_t PALETTE[16] = {
    0x000, 0x556, 0x223, 0xAAB, 0xFFF, 0x5F6, 0xFE4, 0xF93,
    0xF31, 0x3EF, 0xF2B, 0x37F, 0x142, 0x511, 0x215, 0x236
};

// ----------------------------------------------------------------- sounds
AUDIO_STEPS(S_TICK) = { AUDIO_STEP(2600, 0, 4) };
AUDIO_STEPS(S_LOST) = { AUDIO_STEP(500, 220, 220), AUDIO_REST(60), AUDIO_STEP(500, 220, 220) };
AUDIO_STEPS(S_BACK) = { AUDIO_STEP(900, 0, 60), AUDIO_STEP(1400, 0, 100) };
AUDIO_STEPS(S_MOVE) = { AUDIO_STEP(900, 0, 16) };
AUDIO_STEPS(S_JOIN) = { AUDIO_STEP(1200, 0, 40), AUDIO_STEP(1800, 0, 60) };
enum { SFX_TICK, SFX_LOST, SFX_BACK, SFX_MOVE, SFX_JOIN };
static const audio::Effect SOUNDS[] = {
    AUDIO_EFFECT(S_TICK, 1 | audio::SOFT), AUDIO_EFFECT(S_LOST, 9), AUDIO_EFFECT(S_BACK, 8),
    AUDIO_EFFECT(S_MOVE, 3 | audio::SOFT), AUDIO_EFFECT(S_JOIN, 6),
};

// ---------------------------------------------------------------- settings
enum { S_RATE, S_TIMING, S_SIZE, S_POWER, S_LBT, S_RSSI, S_TX, S_SOUND, S_AUTOFIX, S_COUNT };
static const char *const SET_NAME[S_COUNT] = {
    "RATE", "TIMING", "SIZE", "POWER", "LBT", "RSSI", "TRANSMIT", "SOUND", "AUTO REINIT" };
static const uint8_t SET_N[S_COUNT] = { 5, 2, 2, 4, 2, 2, 2, 3, 2 };
static uint8_t set[S_COUNT] = { 2, 1, 0, 0, 0, 1, 1, 1, 0 };
static const uint8_t RATES[5] = { 2, 5, 10, 15, 20 };
static const lora::Power POWERS[4] = { lora::P10DBM, lora::P13DBM, lora::P17DBM, lora::P22DBM };
static const uint8_t POWER_DBM[4] = { 10, 13, 17, 22 };
static bool radioDirty;

static void setValue(char *b, uint8_t i, uint8_t v) {
    switch (i) {
        case S_RATE: sprintf(b, "%d HZ", RATES[v]); break;
        case S_TIMING: strcpy(b, v ? "JITTER" : "FIXED (OLD GAME)"); break;
        case S_SIZE: strcpy(b, v ? "40 B (MAX)" : "26 B"); break;
        case S_POWER: sprintf(b, "%d DBM", POWER_DBM[v]); break;
        case S_LBT: strcpy(b, v ? "ON" : "OFF"); break;
        case S_RSSI: strcpy(b, v ? "ON + NOISE" : "OFF"); break;
        case S_TX: strcpy(b, v ? "ON" : "OFF (LISTEN)"); break;
        case S_SOUND: strcpy(b, v == 0 ? "OFF" : v == 1 ? "ALARMS" : "TICK + ALARMS"); break;
        case S_AUTOFIX: strcpy(b, v ? "AFTER 10S QUIET" : "OFF"); break;
    }
}

// ------------------------------------------------------------------ probe
// One frame per radio packet. Every field the other units need to show both
// directions of the link: my seq (loss), my clock (RTT, drift), and what I
// hear of each of them (their "they hear me" line).
enum : uint8_t { T_PROBE = 0x70, MAXPEERS = 3 };
#pragma pack(push, 1)
struct View { uint8_t id, loss; int8_t rssi; };   // loss 255 = unknown, rssi 0 = unknown
struct Probe {
    uint8_t id, cfg;        // cfg: rate idx (0-2), jitter (3), lbt (4), rssi (5), power idx (6-7)
    uint16_t seq;
    uint32_t ts;            // sender's millis()
    uint8_t echoId, pad;    // RTT: the probe of echoId's that I heard last, and its ts
    uint16_t hold;          //      ms between hearing it and sending this
    uint32_t echoTs;
    View view[MAXPEERS];
    uint8_t fill[14];       // only sent with SIZE 40
};
#pragma pack(pop)
static const uint8_t PROBE_MIN = sizeof(Probe) - 14;   // 26

// ------------------------------------------------------------------- peers
struct Peer {
    bool used, lost, haveSeq, haveDrift;
    uint8_t id, cfg;
    uint16_t lastSeq;
    uint32_t rx, missed, firstRx, lastRx, gapMax, lostAt;
    uint16_t drops1, drops2, reboots;
    int16_t rssi, rssiMin, rssiMax; int32_t rssiSum; uint32_t rssiN;
    uint16_t rtt, rttMin, rttMax; uint32_t rttSum, rttN;
    uint32_t echoTs, echoAt;
    uint8_t theirLoss; int8_t theirRssi; uint32_t theirAt;
    uint16_t bRx[10], bExp[10];             // per-second bins for the 10 s loss figure
    uint8_t hRx[60]; int8_t hRssi[60];      // last 60 s, for the graph
    int32_t offMin, offFirst; uint32_t offFirstAt, offAt; int32_t driftPpm;   // clock drift
};
static Peer peers[MAXPEERS];
static uint8_t selPeer;

// ------------------------------------------------------------------ state
enum { PG_LIVE, PG_GRAPH, PG_RADIO, PG_LOG, PG_SETUP, PG_COUNT };
static const char *const PAGE_NAME[PG_COUNT] = { "LIVE", "GRAPH", "RADIO", "LOG", "SETUP" };
static uint8_t page, setSel, myId, binIdx, histIdx;
static lora::Status radio = lora::OFF;
static bool applyPending = true;           // first frame draws "starting radio", then begins
static uint16_t seq, idClash, peersFull, reinits, autoReinits;
static uint32_t nextTx, lastTxAt, lastSecond, startAt, lastAnyRx, lastReinitAt, lastNoiseQ;
static uint32_t lastBytes, lastByteAt, bytesPerSec, lastTxFrames, txPerSec;
static int16_t noiseFloor; static uint32_t noiseAt;
static bool auxWasLow; static uint32_t auxLowSince, auxBusyMs, auxPct; static uint16_t auxLong;
static uint32_t rngState = 0x1234567;
static uint32_t rnd() { rngState ^= rngState << 13; rngState ^= rngState >> 17; rngState ^= rngState << 5; return rngState; }

// -------------------------------------------------------------------- log
struct Ev { uint32_t t; char s[26]; };
enum { NEV = 15 };
static Ev evs[NEV];
static uint8_t evHead, evN;
static void logEv(const char *fmt, ...) {
    Ev &e = evs[evHead];
    e.t = millis() - startAt;
    va_list ap; va_start(ap, fmt);
    vsnprintf(e.s, sizeof(e.s), fmt, ap);
    va_end(ap);
    evHead = (uint8_t)((evHead + 1) % NEV);
    if (evN < NEV) evN++;
}

// 0.4S / 12S / 3M
static void fmtDur(char *b, uint32_t ms) {
    if (ms < 10000) sprintf(b, "%u.%uS", (unsigned)(ms / 1000), (unsigned)(ms % 1000 / 100));
    else if (ms < 600000) sprintf(b, "%uS", (unsigned)(ms / 1000));
    else sprintf(b, "%uM", (unsigned)(ms / 60000));
}
static void fmtClock(char *b, uint32_t ms) {
    uint32_t s = ms / 1000;
    sprintf(b, "%02u:%02u", (unsigned)(s / 60 % 100), (unsigned)(s % 60));
}

// ---------------------------------------------------------------- helpers
static int text(int x, int y, uint8_t c, const char *fmt, ...) {
    char b[40];
    va_list ap; va_start(ap, fmt);
    vsnprintf(b, sizeof(b), fmt, ap);
    va_end(ap);
    return text35(x, y, b, c);
}
static void textC(int y, const char *s, uint8_t c) { text35(64 - text35Width(s) / 2, y, s, c); }

static uint8_t loss10(const Peer &p) {
    uint32_t r = 0, e = 0;
    for (uint8_t i = 0; i < 10; i++) { r += p.bRx[i]; e += p.bExp[i]; }
    if (!e) return 255;
    if (r >= e) return 0;
    return (uint8_t)(100 - r * 100 / e);
}
static uint8_t lossAll(const Peer &p) {
    uint32_t e = p.rx + p.missed;
    return e ? (uint8_t)(p.missed * 100 / e) : 255;
}
static uint8_t cfgByte() {
    return (uint8_t)((set[S_RATE] & 7) | (set[S_TIMING] << 3) | (set[S_LBT] << 4) | (set[S_RSSI] << 5) | (set[S_POWER] << 6));
}
static uint8_t nPeers() { uint8_t n = 0; for (auto &p : peers) if (p.used) n++; return n; }
static Peer *selected() {
    uint8_t k = 0;
    for (auto &p : peers) if (p.used && k++ == selPeer) return &p;
    selPeer = 0;
    for (auto &p : peers) if (p.used) return &p;
    return nullptr;
}

static void clearStats() {
    memset(peers, 0, sizeof(peers));
    evHead = evN = 0;
    idClash = peersFull = reinits = autoReinits = 0;
    auxLong = 0; auxBusyMs = 0; auxPct = 0;
    startAt = millis();
    lastAnyRx = 0;
    logEv("STATS CLEARED");
}

// ------------------------------------------------------------------ radio
static void radioStart() {
    lora::Config c = { POWERS[set[S_POWER]], set[S_LBT] != 0, set[S_RSSI] != 0, set[S_RSSI] != 0 };
    radio = lora::begin(c);
    lastReinitAt = millis();
    auxWasLow = false;
    lastBytes = 0; lastTxFrames = 0; lastByteAt = millis();
    noiseFloor = 0; noiseAt = 0;
    if (radio == lora::READY) {
        rngState ^= lora::entropy();
        if (!rngState) rngState = 0x2545F491u;
        nextTx = millis() + rnd() % 100;
        logEv("RADIO OK %dDBM%s%s", POWER_DBM[set[S_POWER]], set[S_LBT] ? " LBT" : "", set[S_RSSI] ? " RSSI" : "");
    } else {
        logEv(radio == lora::NO_RADIO ? "RADIO: NO ANSWER" : "RADIO: CFG FAIL");
    }
}

static void sendProbe(uint32_t now) {
    Probe m;
    memset(&m, 0, sizeof(m));
    m.id = myId; m.cfg = cfgByte(); m.seq = ++seq; m.ts = now;
    // Echo one peer per probe, round robin, for its RTT.
    static uint8_t rr;
    for (uint8_t k = 0; k < MAXPEERS; k++) {
        Peer &p = peers[(rr + k) % MAXPEERS];
        if (p.used && p.echoAt && now - p.echoAt < 3000) {
            m.echoId = p.id; m.echoTs = p.echoTs; m.hold = (uint16_t)(now - p.echoAt);
            rr = (uint8_t)((rr + k + 1) % MAXPEERS);
            break;
        }
    }
    uint8_t v = 0;
    for (auto &p : peers) {
        if (!p.used) continue;
        bool fresh = now - p.lastRx < 3000;
        m.view[v].id = p.id;
        m.view[v].loss = fresh ? loss10(p) : 100;
        m.view[v].rssi = fresh ? (int8_t)(p.rssi < -127 ? -127 : p.rssi) : 0;
        v++;
    }
    for (uint8_t i = 0; i < sizeof(m.fill); i++) m.fill[i] = (uint8_t)(0x55 ^ i);
    lora::send(T_PROBE, &m, set[S_SIZE] ? sizeof(m) : PROBE_MIN);
    lastTxAt = now;
}

static void sfx(uint8_t id) {
    if (set[S_SOUND] == 0) return;
    if (id == SFX_TICK && set[S_SOUND] != 2) return;
    audio::sfx(id);
}

static void onProbe(const Probe &m, int16_t rssi, uint32_t now) {
    if (m.id == myId) { idClash++; return; }
    Peer *p = nullptr;
    for (auto &q : peers) if (q.used && q.id == m.id) p = &q;
    if (!p) {
        for (auto &q : peers) if (!q.used) { p = &q; break; }
        if (!p) { peersFull++; return; }
        memset(p, 0, sizeof(*p));
        p->used = true; p->id = m.id; p->firstRx = now; p->rssiMin = 0; p->rttMin = 0xFFFF;
        p->theirLoss = 255;
        logEv("P%d JOINED", m.id);
        audio::sfx(SFX_JOIN);
    } else {
        uint32_t gap = now - p->lastRx;
        if (gap > p->gapMax) p->gapMax = gap;
        if (gap > 1000) p->drops1++;
        if (gap > 2000) p->drops2++;
        char d[12]; fmtDur(d, gap);
        if (p->lost) { logEv("P%d BACK AFTER %s", m.id, d); sfx(SFX_BACK); }
        else if (gap > 1000) logEv("P%d GAP %s", m.id, d);
    }
    p->lost = false;
    p->cfg = m.cfg;
    // Sequence: gaps are lost packets. A big step back means it rebooted.
    if (p->haveSeq) {
        uint16_t d = (uint16_t)(m.seq - p->lastSeq);
        if (d == 0) return;                                   // duplicate
        if (d > 32768) { p->reboots++; logEv("P%d RESTARTED", m.id); d = 1; }
        p->missed += d - 1u;
        p->bExp[binIdx] += d;
    } else p->bExp[binIdx] += 1;
    p->haveSeq = true; p->lastSeq = m.seq;
    p->rx++; p->bRx[binIdx]++;
    if (p->hRx[histIdx] < 255) p->hRx[histIdx]++;
    p->lastRx = now; lastAnyRx = now;
    if (rssi) {
        p->rssi = rssi;
        if (!p->rssiN || rssi < p->rssiMin) p->rssiMin = rssi;
        if (!p->rssiN || rssi > p->rssiMax) p->rssiMax = rssi;
        p->rssiSum += rssi; p->rssiN++;
        p->hRssi[histIdx] = (int8_t)(rssi < -127 ? -127 : rssi);
    }
    if (m.echoId == myId && m.echoTs) {
        uint32_t rtt = now - m.echoTs - m.hold;
        if (rtt < 5000) {
            p->rtt = (uint16_t)rtt; p->rttSum += rtt; p->rttN++;
            if (rtt < p->rttMin) p->rttMin = (uint16_t)rtt;
            if (rtt > p->rttMax) p->rttMax = (uint16_t)rtt;
        }
    }
    p->echoTs = m.ts; p->echoAt = now;
    for (uint8_t i = 0; i < MAXPEERS; i++)
        if (m.view[i].id == myId) { p->theirLoss = m.view[i].loss; p->theirRssi = m.view[i].rssi; p->theirAt = now; }
    // Clock drift: the smallest (their clock - mine) in each 10 s, against the first.
    int32_t off = (int32_t)(m.ts - now);
    if (!p->offAt || off < p->offMin) p->offMin = off;
    if (!p->offAt) p->offAt = now;
    if (now - p->offAt >= 10000) {
        if (!p->offFirstAt) { p->offFirst = p->offMin; p->offFirstAt = now; }
        else if (now - p->offFirstAt >= 20000) {
            p->driftPpm = (int32_t)((int64_t)(p->offMin - p->offFirst) * 1000000 / (int64_t)(now - p->offFirstAt));
            p->haveDrift = true;
        }
        p->offAt = now;
        p->offMin = off;
    }
    sfx(SFX_TICK);
}

static void everySecond(uint32_t now) {
    const lora::Stats &s = lora::stats();
    bytesPerSec = s.rxBytes - lastBytes; lastBytes = s.rxBytes;
    txPerSec = (uint16_t)(s.txFrames - lastTxFrames); lastTxFrames = s.txFrames;
    auxPct = auxBusyMs / 10; auxBusyMs = 0;
    binIdx = (uint8_t)((binIdx + 1) % 10);
    histIdx = (uint8_t)((histIdx + 1) % 60);
    for (auto &p : peers) {
        p.bRx[binIdx] = 0; p.bExp[binIdx] = 0;
        p.hRx[histIdx] = 0; p.hRssi[histIdx] = 0;
    }
    (void)now;
}

// Every pass of loop(), not just once a frame: sends land on the millisecond.
static void pollRadio() {
    uint32_t now = millis();
    if (radio != lora::READY) return;
    lora::Frame f;
    while (lora::recv(f)) {
        if (f.type == T_PROBE && f.len >= PROBE_MIN) {
            Probe m;
            memset(&m, 0, sizeof(m));
            memcpy(&m, f.data, f.len < sizeof(m) ? f.len : sizeof(m));
            onProbe(m, f.rssi, now);
        }
    }
    int16_t nf, nl;
    if (lora::noise(nf, nl)) { noiseFloor = nf; noiseAt = now; }
    static uint32_t seenBytes;
    const lora::Stats &s = lora::stats();
    if (s.rxBytes != seenBytes) { seenBytes = s.rxBytes; lastByteAt = now; }
    if (set[S_TX] && (int32_t)(now - nextTx) >= 0) {
        uint32_t period = 1000u / RATES[set[S_RATE]];
        if (set[S_TIMING]) nextTx = now + period * (60 + rnd() % 81) / 100;   // 60-140% of the period
        else { nextTx += period; if ((int32_t)(now - nextTx) > (int32_t)period) nextTx = now + period; }
        sendProbe(now);
    }
    if (set[S_RSSI] && now - lastNoiseQ > 1000 && now - lastTxAt > 60 && lora::txIdle() && !lora::busy()) {
        lora::queryNoise();
        lastNoiseQ = now;
    }
    // AUX: busy share, and long lows (the module rebooting or hung).
    bool low = lora::busy();
    if (low && !auxWasLow) auxLowSince = now;
    if (!low && auxWasLow) {
        uint32_t d = now - auxLowSince;
        auxBusyMs += d;
        if (d > 150) { auxLong++; logEv("AUX LOW %uMS", (unsigned)d); }
    }
    auxWasLow = low;
}

// ------------------------------------------------------------------ update
static void update() {
    uint32_t now = millis();
    if (applyPending) return;               // handled after the "applying" frame is drawn
    while (now - lastSecond >= 1000) { lastSecond += 1000; everySecond(now); }
    for (auto &p : peers) {
        if (!p.used || p.lost || now - p.lastRx <= 2000) continue;
        p.lost = true; p.lostAt = now;
        logEv("P%d LOST", p.id);
        sfx(SFX_LOST);
    }
    if (set[S_AUTOFIX] && radio == lora::READY && nPeers() && now - lastAnyRx > 10000 && now - lastReinitAt > 10000) {
        bool allLost = true;
        for (auto &p : peers) if (p.used && !p.lost) allLost = false;
        if (allLost) { autoReinits++; logEv("AUTO REINIT"); applyPending = true; return; }
    }
    uint8_t np = nPeers();
    if (chgame.justPressed(LEFT_BUTTON) || chgame.justPressed(RIGHT_BUTTON)) {
        uint8_t was = page;
        page = (uint8_t)((page + (chgame.justPressed(RIGHT_BUTTON) ? 1 : PG_COUNT - 1)) % PG_COUNT);
        audio::sfx(SFX_MOVE);
        if (was == PG_SETUP && radioDirty) { radioDirty = false; logEv("SETTINGS CHANGED"); applyPending = true; reinits++; }
    }
    if (page == PG_SETUP) {
        if (chgame.justPressed(UP_BUTTON)) setSel = (uint8_t)((setSel + S_COUNT - 1) % S_COUNT);
        if (chgame.justPressed(DOWN_BUTTON)) setSel = (uint8_t)((setSel + 1) % S_COUNT);
        if (chgame.justPressed(A_BUTTON)) {
            set[setSel] = (uint8_t)((set[setSel] + 1) % SET_N[setSel]);
            audio::sfx(SFX_MOVE);
            if (setSel == S_POWER || setSel == S_LBT || setSel == S_RSSI) radioDirty = true;
            if (setSel == S_RATE || setSel == S_TIMING) nextTx = now;
        }
    } else if (np) {
        if (chgame.justPressed(UP_BUTTON)) selPeer = (uint8_t)((selPeer + np - 1) % np);
        if (chgame.justPressed(DOWN_BUTTON)) selPeer = (uint8_t)((selPeer + 1) % np);
    }
    if (chgame.justPressed(B_BUTTON) && page != PG_SETUP) { reinits++; logEv("MANUAL REINIT"); applyPending = true; }
    if (chgame.justPressed(START_BUTTON)) clearStats();
}

// -------------------------------------------------------------------- draw
static uint8_t statusOf(const Peer *p, uint32_t now, char *b) {
    if (radio != lora::READY) { strcpy(b, radio == lora::NO_RADIO ? "NO RADIO" : "RADIO FAIL"); return C_RED; }
    if (!p) { strcpy(b, "LISTENING"); return C_DIM; }
    uint32_t gap = now - p->lastRx;
    char d[12]; fmtDur(d, gap);
    if (p->lost) { sprintf(b, "LOST %s", d); return C_RED; }
    if (gap > 600) { sprintf(b, "GAP %s", d); return C_YEL; }
    strcpy(b, "LINKED"); return C_GREEN;
}

static void peerCfg(char *b, uint8_t c) {
    sprintf(b, "%dHZ %s %dDBM%s%s", RATES[(c & 7) < 5 ? (c & 7) : 2], (c & 8) ? "JIT" : "FIX",
            POWER_DBM[c >> 6], (c & 16) ? " LBT" : "", (c & 32) ? "" : " NORSSI");
}

static void drawHeader() {
    gfx_fillRect(0, 0, 128, 8, C_HEAD);
    text(1, 1, C_CYAN, "LINK TEST");
    text(40, 1, C_TXT, "ID %d", myId);
    text35(127 - text35Width(PAGE_NAME[page]), 1, PAGE_NAME[page], C_YEL);
    for (uint8_t i = 0; i < PG_COUNT; i++) gfx_fillRect(54 + i * 4 + 14, 9, 2, 1, i == page ? C_YEL : C_GRID);
}
static void drawFooter(const char *s) { gfx_hline(0, 120, 128, C_GRID); text35(1, 122, s, C_DIM); }

static void fmtLoss(char *b, uint8_t l) { if (l == 255) strcpy(b, "--"); else sprintf(b, "%d%%", l); }

static void drawLive(uint32_t now) {
    Peer *p = selected();
    char b[32], d[12];
    uint8_t c = statusOf(p, now, b);
    text35x2(64 - text35Width(b), 12, b, c);
    if (!p) {
        if (radio == lora::READY) {
            textC(34, "NO OTHER UNIT HEARD YET", C_TXT);
            text(1, 50, C_TXT, "SENDING %d/S  SENT %u", (int)txPerSec, (unsigned)lora::stats().txFrames);
            text(1, 58, C_TXT, "BYTES FROM MODULE %u", (unsigned)lora::stats().rxBytes);
            if (!set[S_TX]) textC(70, "TRANSMIT IS OFF", C_ORG);
        } else {
            uint8_t n; const uint8_t *r = lora::cfgReply(n);
            textC(34, n ? "MODULE WON'T TAKE SETTINGS" : "NOTHING ON THE UART", C_TXT);
            int x = 4;
            for (uint8_t i = 0; i < n && i < 11; i++) x = text(x, 46, C_DIM, "%02X ", r[i]);
            textC(60, "CHECK WIRING, B TO RETRY", C_TXT);
        }
        drawFooter("B REINIT  START CLEAR  < > PAGE");
        return;
    }
    uint8_t np = nPeers();
    text(1, 25, C_WHITE, "PEER %d", p->id);
    if (np > 1) text(46, 25, C_DIM, "%d/%d", selPeer + 1, np);
    peerCfg(b, p->cfg);
    text35(127 - text35Width(b), 25, b, p->cfg == cfgByte() ? C_DIM : C_ORG);

    int y = 34;
    char l1[8], l2[8];
    fmtLoss(l1, now - p->lastRx > 1000 ? 255 : loss10(*p)); fmtLoss(l2, lossAll(*p));
    uint8_t ls = loss10(*p);
    text(1, y, C_TXT, "RX/S"); text(20, y, C_WHITE, "%d", p->bRx[(binIdx + 9) % 10]);
    text(36, y, C_TXT, "LOSS 10S"); text(70, y, ls == 255 || ls < 10 ? C_WHITE : ls < 30 ? C_YEL : C_RED, "%s", l1);
    text(90, y, C_TXT, "ALL"); text(106, y, C_WHITE, "%s", l2);
    y += 8;
    fmtDur(d, now - p->lastRx);
    text(1, y, C_TXT, "GAP NOW"); text(32, y, C_WHITE, "%s", d);
    fmtDur(d, p->gapMax);
    text(62, y, C_TXT, "MAX"); text(78, y, p->gapMax > 2000 ? C_RED : p->gapMax > 1000 ? C_YEL : C_WHITE, "%s", d);
    y += 8;
    text(1, y, C_TXT, "DROPOUTS >1S"); text(52, y, p->drops1 ? C_YEL : C_WHITE, "%d", p->drops1);
    text(70, y, C_TXT, ">2S"); text(86, y, p->drops2 ? C_RED : C_WHITE, "%d", p->drops2);
    y += 8;
    if (p->rssiN) {
        text(1, y, C_TXT, "RSSI"); text(20, y, C_WHITE, "%d", p->rssi);
        text(44, y, C_TXT, "MIN %d AVG %d", p->rssiMin, (int)(p->rssiSum / (int32_t)p->rssiN));
    } else text(1, y, C_DIM, set[S_RSSI] ? "RSSI --" : "RSSI OFF (SETUP)");
    y += 8;
    if (noiseAt && now - noiseAt < 5000) {
        text(1, y, C_TXT, "NOISE"); text(24, y, C_WHITE, "%d", noiseFloor);
        if (p->rssiN) text(52, y, C_TXT, "MARGIN %d DB", p->rssi - noiseFloor);
    } else text(1, y, C_DIM, "NOISE --");
    y += 8;
    if (p->rttN) {
        text(1, y, C_TXT, "RTT"); text(16, y, C_WHITE, "%dMS", p->rtt);
        text(44, y, C_TXT, "MIN %d MAX %d", p->rttMin, p->rttMax);
    } else text(1, y, C_DIM, "RTT --");
    y += 8;
    text(1, y, C_TXT, "THEY HEAR ME");
    if (p->theirAt && now - p->theirAt < 3000) {
        uint8_t ok = p->theirLoss == 255 ? 255 : (uint8_t)(100 - p->theirLoss);
        fmtLoss(l1, ok);
        text(54, y, ok == 255 || ok > 90 ? C_GREEN : ok > 70 ? C_YEL : C_RED, "%s", l1);
        if (p->theirRssi) text(76, y, C_TXT, "%dDBM", p->theirRssi);
    } else text(54, y, C_RED, "NO REPORT");
    y += 8;
    text(1, y, C_TXT, "ME TX/S"); text(32, y, C_WHITE, "%d", (int)txPerSec);
    text(48, y, C_TXT, "FULL"); text(68, y, lora::stats().txFull ? C_RED : C_WHITE, "%d", lora::stats().txFull);
    if (p->haveDrift) text(84, y, C_DIM, "%+dPPM", (int)p->driftPpm);
    // Last 60 s, packets per second (red = nothing heard that second).
    int top = 106, h = 12;
    uint8_t rate = RATES[(p->cfg & 7) < 5 ? (p->cfg & 7) : 2];
    for (uint8_t i = 0; i < 60; i++) {
        uint8_t k = (uint8_t)((histIdx + 1 + i) % 60);
        if (k == histIdx) continue;
        uint8_t v = p->hRx[k];
        int x = 4 + i * 2;
        if (now - p->firstRx < (uint32_t)(60 - i) * 1000) continue;
        if (!v) { gfx_fillRect(x, top + h - 2, 2, 2, C_RED); continue; }
        int hh = v * h / (rate ? rate : 10); if (hh > h) hh = h; if (hh < 1) hh = 1;
        gfx_fillRect(x, top + h - hh, 2, hh, v * 10 >= rate * 9 ? C_DKGRN : C_YEL);
    }
    drawFooter("UP/DN PEER  B REINIT  START CLR");
}

static void drawGraph(uint32_t now) {
    Peer *p = selected();
    if (!p) { textC(50, "NO PEER YET", C_DIM); drawFooter("< > PAGE"); return; }
    uint8_t rate = RATES[(p->cfg & 7) < 5 ? (p->cfg & 7) : 2];
    text(1, 12, C_TXT, "PEER %d  RX/S, LAST 60S", p->id);
    int top = 20, h = 36;
    gfx_rect(3, top - 1, 122, h + 2, C_GRID);
    gfx_hline(4, top + h - h * 9 / 10, 120, C_GRID);           // 90% of its rate
    for (uint8_t i = 0; i < 60; i++) {
        uint8_t k = (uint8_t)((histIdx + 1 + i) % 60);
        if (k == histIdx || now - p->firstRx < (uint32_t)(60 - i) * 1000) continue;
        uint8_t v = p->hRx[k];
        int x = 4 + i * 2;
        if (!v) { gfx_fillRect(x, top, 2, h, C_DKRED); continue; }
        int hh = v * h / rate; if (hh > h) hh = h;
        gfx_fillRect(x, top + h - hh, 2, hh, v * 10 >= rate * 9 ? C_GREEN : C_YEL);
    }
    text(1, 60, C_TXT, "RSSI DBM (-40 TOP, -130 BOTTOM)");
    top = 68; h = 44;
    gfx_rect(3, top - 1, 122, h + 2, C_GRID);
    auto ymap = [&](int dbm) { if (dbm > -40) dbm = -40; if (dbm < -130) dbm = -130; return top + (-40 - dbm) * h / 90; };
    for (int g = -60; g >= -120; g -= 20) for (int x = 4; x < 124; x += 4) gfx_pixel(x, ymap(g), C_GRID);
    if (noiseAt && now - noiseAt < 5000) gfx_hline(4, ymap(noiseFloor), 120, C_PINK);
    int px = -1, py = 0;
    for (uint8_t i = 0; i < 60; i++) {
        uint8_t k = (uint8_t)((histIdx + 1 + i) % 60);
        int8_t r = p->hRssi[k];
        if (!r || k == histIdx) { px = -1; continue; }
        int x = 4 + i * 2, y = ymap(r);
        if (px >= 0) gfx_line(px, py, x, y, C_CYAN); else gfx_fillRect(x, y, 2, 1, C_CYAN);
        px = x; py = y;
    }
    drawFooter(set[S_RSSI] ? "PINK LINE: NOISE FLOOR" : "RSSI IS OFF IN SETUP");
}

static void drawRadio(uint32_t now) {
    const lora::Stats &s = lora::stats();
    char d[12];
    int y = 12;
    const char *st = radio == lora::READY ? "READY" : radio == lora::NO_RADIO ? "NO ANSWER" : radio == lora::CFG_FAIL ? "CFG FAIL" : "OFF";
    text(1, y, C_TXT, "RADIO"); text(26, y, radio == lora::READY ? C_GREEN : C_RED, "%s", st);
    text(66, y, C_DIM, "%dDBM%s%s", POWER_DBM[set[S_POWER]], set[S_LBT] ? " LBT" : "", set[S_RSSI] ? " RSSI" : "");
    y += 8; fmtClock(d, now - startAt);
    text(1, y, C_TXT, "UP %s  REINITS %d  AUTO %d", d, reinits, autoReinits);
    y += 10;
    text(1, y, C_TXT, "TX FRAMES"); text(44, y, C_WHITE, "%u", (unsigned)s.txFrames);
    text(76, y, C_TXT, "/S"); text(86, y, C_WHITE, "%d", (int)txPerSec);
    y += 8;
    text(1, y, C_TXT, "TX BUFFER FULL"); text(62, y, s.txFull ? C_RED : C_WHITE, "%u", (unsigned)s.txFull);
    y += 8;
    text(1, y, C_TXT, "RX FRAMES"); text(44, y, C_WHITE, "%u", (unsigned)s.rxFrames);
    text(76, y, C_TXT, "BAD CRC"); text(106, y, s.rxBadCrc ? C_YEL : C_WHITE, "%u", (unsigned)s.rxBadCrc);
    y += 8;
    text(1, y, C_TXT, "RX BYTES"); text(40, y, C_WHITE, "%u", (unsigned)s.rxBytes);
    text(76, y, C_TXT, "B/S"); text(92, y, C_WHITE, "%u", (unsigned)bytesPerSec);
    y += 8;
    fmtDur(d, now - lastByteAt);
    text(1, y, C_TXT, "LAST BYTE FROM MODULE"); text(90, y, now - lastByteAt > 3000 ? C_RED : C_WHITE, "%s", d);
    y += 10;
    text(1, y, C_TXT, "UART OVERRUN"); text(56, y, s.uartOverrun ? C_RED : C_WHITE, "%u", (unsigned)s.uartOverrun);
    text(76, y, C_TXT, "RING"); text(96, y, s.rxRingFull ? C_RED : C_WHITE, "%u", (unsigned)s.rxRingFull);
    y += 8;
    text(1, y, C_TXT, "UART NOISE"); text(48, y, s.uartNoise ? C_YEL : C_WHITE, "%u", (unsigned)s.uartNoise);
    text(76, y, C_TXT, "FRAMING"); text(108, y, s.uartFraming ? C_YEL : C_WHITE, "%u", (unsigned)s.uartFraming);
    y += 10;
    text(1, y, C_TXT, "AUX"); text(16, y, lora::busy() ? C_YEL : C_GREEN, lora::busy() ? "LOW" : "HIGH");
    text(40, y, C_TXT, "BUSY %d%%", (int)auxPct);
    text(80, y, C_TXT, "LONG"); text(100, y, auxLong ? C_RED : C_WHITE, "%d", auxLong);
    y += 8;
    if (noiseAt && now - noiseAt < 5000) text(1, y, C_TXT, "NOISE FLOOR %d DBM", noiseFloor);
    else text(1, y, C_DIM, set[S_RSSI] ? "NOISE FLOOR --" : "NOISE FLOOR OFF");
    y += 8;
    text(1, y, idClash || peersFull ? C_ORG : C_DIM, "ID CLASH %d  PEERS FULL %d", idClash, peersFull);
    drawFooter("B REINIT  START CLEAR");
}

static void drawLog() {
    if (!evN) textC(50, "NOTHING YET", C_DIM);
    for (uint8_t i = 0; i < evN; i++) {
        const Ev &e = evs[(evHead + NEV - 1 - i) % NEV];
        char t[8]; fmtClock(t, e.t);
        int y = 12 + i * 7;
        uint8_t c = strstr(e.s, "LOST") ? C_RED : strstr(e.s, "BACK") ? C_GREEN : strstr(e.s, "GAP") ? C_YEL : C_TXT;
        text35(1, y, t, C_DIM);
        text35(24, y, e.s, c);
    }
    drawFooter("NEWEST FIRST  START CLEAR");
}

static void drawSetup() {
    char b[24];
    for (uint8_t i = 0; i < S_COUNT; i++) {
        int y = 13 + i * 10;
        bool sel = i == setSel;
        if (sel) gfx_fillRect(0, y - 2, 128, 9, C_SEL);
        bool radioSet = i == S_POWER || i == S_LBT || i == S_RSSI;
        text35(3, y, SET_NAME[i], sel ? C_WHITE : radioSet ? C_ORG : C_TXT);
        setValue(b, i, set[i]);
        text35(125 - text35Width(b), y, b, sel ? C_YEL : C_CYAN);
    }
    text35(3, 104, radioDirty ? "SENT TO RADIO WHEN YOU LEAVE" : "ORANGE: SAVED IN THE RADIO", radioDirty ? C_ORG : C_DIM);
    drawFooter("UP/DN PICK  A CHANGE  < > LEAVE");
}

static void draw() {
    uint32_t now = millis();
    gfx_fillRect(0, 0, 128, 128, C_K);
    drawHeader();
    if (applyPending) {
        textC(52, "STARTING RADIO...", C_CYAN);
        textC(62, "ABOUT 2 SECONDS", C_DIM);
        return;
    }
    switch (page) {
        case PG_LIVE: drawLive(now); break;
        case PG_GRAPH: drawGraph(now); break;
        case PG_RADIO: drawRadio(now); break;
        case PG_LOG: drawLog(); break;
        case PG_SETUP: drawSetup(); break;
    }
}

// ------------------------------------------------------------------ entry
void setup() {
    chgame.boot();
    gfx_begin(GFX_DIV2, GFX_12BPP);
    pal::init(PALETTE);
    pal::setCycling(false);
    audio::begin(SOUNDS, sizeof(SOUNDS) / sizeof(SOUNDS[0]));
    chgame.setFrameRate(30);
    myId = (uint8_t)(1 + lora::chipId() % 250);    // the same every boot of this handheld
    startAt = lastSecond = millis();
    logEv("BOOT, ID %d", myId);
}

static bool drewApply;
void loop() {
    pollRadio();
    if (!chgame.nextFrame()) return;
    chgame.pollButtons();
    if (applyPending && drewApply) {         // the "starting radio" frame is on screen: now block
        radioStart();
        applyPending = false; drewApply = false;
        lastSecond = millis();
    }
    update();
    pal::tick();
    audio::update();
    gfx_wait();
    pal::commit();
    draw();
    if (applyPending) drewApply = true;
    gfx_flushAsync();
}
