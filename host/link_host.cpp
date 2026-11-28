// The radio, for the PC harness: each copy of the game is a "node" (VZ_NODE=0..3)
// on a localhost UDP port, and every frame sent goes to all the other nodes.
// VZ_DROP=percent throws away that share of frames, like a noisy channel.
// Without VZ_NODE there's no radio, as on a CHGame with nothing plugged in.
#include "../Link.h"
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include <stdio.h>
#include <chrono>

namespace lora {
static int sock = -1, node = -1, dropPct = 0;
static Status st = OFF;
// VZ_MUTE=from,to (wall-clock seconds after begin): this node sends nothing
// in that window, like a radio outage.
static double muteFrom = -1, muteTo = -1;
static double since0() {
    static auto t0 = std::chrono::steady_clock::now();
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
}
static Stats sts;
static bool rssiOn;

Status begin(Power p) { Config c = { p, false, false, false }; return begin(c); }
Status begin(const Config &cfg) {
    rssiOn = cfg.rssiByte;
    memset(&sts, 0, sizeof(sts));
    if (sock >= 0) { st = READY; return st; }   // re-init: keep the socket
    const char *n = getenv("VZ_NODE");
    if (!n) return st = NO_RADIO;
    node = atoi(n);
    if (getenv("VZ_DROP")) dropPct = atoi(getenv("VZ_DROP"));
    if (getenv("VZ_MUTE")) { sscanf(getenv("VZ_MUTE"), "%lf,%lf", &muteFrom, &muteTo); since0(); }
    sock = socket(AF_INET, SOCK_DGRAM, 0);
    sockaddr_in a = {};
    a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(INADDR_LOOPBACK); a.sin_port = htons(47000 + node);
    if (bind(sock, (sockaddr *)&a, sizeof(a)) < 0) return st = NO_RADIO;
    fcntl(sock, F_SETFL, O_NONBLOCK);
    return st = READY;
}
Status status() { return st; }
bool send(uint8_t type, const void *payload, uint8_t len) {
    if (st != READY || len > MAX_PAYLOAD) return false;
    if (muteFrom >= 0) { double t = since0(); if (t >= muteFrom && t < muteTo) { sts.txFrames++; return true; } }
    uint8_t buf[MAX_PAYLOAD + 1];
    buf[0] = type; memcpy(buf + 1, payload, len);
    for (int k = 0; k < 4; k++) {
        if (k == node) continue;
        if (dropPct && rand() % 100 < dropPct) continue;
        sockaddr_in a = {};
        a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(INADDR_LOOPBACK); a.sin_port = htons(47000 + k);
        sendto(sock, buf, len + 1, 0, (sockaddr *)&a, sizeof(a));
    }
    sts.txFrames++;
    return true;
}
bool recv(Frame &out) {
    if (st != READY) return false;
    uint8_t buf[MAX_PAYLOAD + 1];
    ssize_t n = ::recv(sock, buf, sizeof(buf), 0);
    if (n < 1) return false;
    out.type = buf[0]; out.len = (uint8_t)(n - 1); memcpy(out.data, buf + 1, out.len);
    out.rssi = rssiOn ? (int16_t)(-60 - rand() % 30) : 0;     // made up: there's no air here
    sts.rxFrames++; sts.rxBytes += (uint32_t)n + 3;
    return true;
}
bool busy() { return false; }
bool txIdle() { return true; }
static bool noiseAsked;
void queryNoise() { noiseAsked = true; }
bool noise(int16_t &f, int16_t &l) {
    if (!noiseAsked) return false;
    noiseAsked = false; f = (int16_t)(-118 + rand() % 6); l = -75;
    return true;
}
const Stats &stats() { return sts; }
const uint8_t *cfgReply(uint8_t &len) { len = 0; return nullptr; }
uint32_t chipId() { const char *n = getenv("VZ_NODE"); return 101u + 37u * (uint32_t)(n ? atoi(n) : 0); }   // ids 102, 139, ... like real handhelds, all different
uint32_t entropy() { return (uint32_t)getpid() * 2654435761u ^ (uint32_t)(node + 1) * 40503u; }
}  // namespace lora
