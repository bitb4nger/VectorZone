// The PC harness: a 4bpp framebuffer, the drawing calls, scripted buttons,
// and frames written out as PPM files. Build and run with run.sh.
#include "CHGame.h"
#include <stdio.h>
#include <stdlib.h>
#include <string>
#include <vector>
#include <chrono>
#include <thread>
#include "font35.h"

void gameSetup();
void gameLoop();

CHGame chgame;
uint32_t millis() {
    static auto t0 = std::chrono::steady_clock::now();
    return (uint32_t)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
}
static uint8_t fb[128][128];
static uint16_t palBase[16];
static int flashIdx = -1, flashFrames = 0;
static uint16_t flashCol;
static int clipX0 = 0, clipY0 = 0, clipX1 = 128, clipY1 = 128;
static long linePixels = 0, lineCalls = 0;
int audio::lastSfx[64];

void CHGame::pollButtons() {
    prev = cur; cur = next;
    for (int i = 0; i < 8; i++) held[i] = (cur & (1 << i)) ? held[i] + 1 : 0;
}
bool CHGame::repeat(uint8_t b, uint8_t delay, uint8_t rate) const {
    if (justPressed(b)) return true;
    for (int i = 0; i < 8; i++) if (b & (1 << i)) {
        if (held[i] > delay && (held[i] - delay) % rate == 0) return true;
    }
    return false;
}

static inline void put(int x, int y, uint8_t c) {
    if (x < clipX0 || x >= clipX1 || y < clipY0 || y >= clipY1) return;
    fb[y][x] = c & 15;
}
void gfx_begin(uint8_t, uint8_t) {}
void gfx_wait() {}
void gfx_clear(uint8_t c) { memset(fb, c, sizeof(fb)); }
void gfx_pixel(int x, int y, uint8_t c) { put(x, y, c); }
void gfx_hline(int x, int y, int w, uint8_t c) { for (int i = 0; i < w; i++) put(x + i, y, c); }
void gfx_vline(int x, int y, int h, uint8_t c) { for (int i = 0; i < h; i++) put(x, y + i, c); }
void gfx_fillRect(int x, int y, int w, int h, uint8_t c) { for (int j = 0; j < h; j++) gfx_hline(x, y + j, w, c); }
void gfx_rect(int x, int y, int w, int h, uint8_t c) {
    gfx_hline(x, y, w, c); gfx_hline(x, y + h - 1, w, c); gfx_vline(x, y, h, c); gfx_vline(x + w - 1, y, h, c);
}
void gfx_line(int x0, int y0, int x1, int y1, uint8_t c) {
    lineCalls++;
    int dx = abs(x1 - x0), sx = x0 < x1 ? 1 : -1, dy = -abs(y1 - y0), sy = y0 < y1 ? 1 : -1, e = dx + dy;
    for (;;) {
        put(x0, y0, c); linePixels++;
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * e;
        if (e2 >= dy) { e += dy; x0 += sx; }
        if (e2 <= dx) { e += dx; y0 += sy; }
    }
}
void gfx_circle(int cx, int cy, int r, uint8_t c) {
    int x = r, y = 0, e = 1 - r;
    while (x >= y) {
        put(cx + x, cy + y, c); put(cx - x, cy + y, c); put(cx + x, cy - y, c); put(cx - x, cy - y, c);
        put(cx + y, cy + x, c); put(cx - y, cy + x, c); put(cx + y, cy - x, c); put(cx - y, cy - x, c);
        y++;
        if (e < 0) e += 2 * y + 1; else { x--; e += 2 * (y - x) + 1; }
    }
}
void gfx_fillCircle(int cx, int cy, int r, uint8_t c) {
    for (int dy = -r; dy <= r; dy++) {
        int w = 0;
        while ((w + 1) * (w + 1) + dy * dy <= r * r) w++;
        gfx_hline(cx - w, cy + dy, 2 * w + 1, c);
    }
}
void gfx_dither(int x, int y, int w, int h, uint8_t c, uint8_t phase) {
    for (int j = 0; j < h; j++) for (int i = 0; i < w; i++) if (((x + i + y + j + phase) & 1) == 0) put(x + i, y + j, c);
}
void gfx_setClip(int x, int y, int w, int h) {
    clipX0 = x < 0 ? 0 : x; clipY0 = y < 0 ? 0 : y;
    clipX1 = x + w > 128 ? 128 : x + w; clipY1 = y + h > 128 ? 128 : y + h;
}
void gfx_resetClip() { clipX0 = clipY0 = 0; clipX1 = clipY1 = 128; }

static void glyph(int x, int y, char ch, uint8_t c, int s) {
    if (ch >= 'a' && ch <= 'z') ch -= 32;
    if (ch < 32 || ch >= 96) return;
    const unsigned char *g = FONT35[ch - 32];
    for (int r = 0; r < 5; r++) for (int b = 0; b < 3; b++)
        if (g[r] & (1 << (2 - b))) for (int i = 0; i < s; i++) for (int j = 0; j < s; j++) put(x + b * s + i, y + r * s + j, c);
}
int text35(int x, int y, const char *s, uint8_t c) { for (; *s; s++, x += 4) glyph(x, y, *s, c, 1); return x; }
int text35Width(const char *s) { int n = (int)strlen(s); return n ? n * 4 - 1 : 0; }
void text35x2(int x, int y, const char *s, uint8_t c) { for (; *s; s++, x += 8) glyph(x, y, *s, c, 2); }

void pal::init(const uint16_t *base) { memcpy(palBase, base, sizeof(palBase)); }
void pal::setCycling(bool) {}
void pal::flash(uint8_t index, uint16_t rgb444, uint8_t frames) { flashIdx = index; flashCol = rgb444; flashFrames = frames; }
void pal::tick() { if (flashFrames && !--flashFrames) flashIdx = -1; }
void pal::commit() {}

void audio::begin(const Effect *, uint8_t, bool) {}
void audio::sfx(uint8_t id) { if (id < 64) lastSfx[id]++; }
void audio::update() {}

// ------------------------------------------------------------------ driver
static int traceEvery = 30;
void hostTrace(uint16_t frame, uint8_t state, uint8_t wave, int8_t hp, uint32_t score, uint8_t bots, uint8_t toSpawn, int16_t y, int16_t fuel, int16_t speed) {
    if (traceEvery && frame % traceEvery == 0)
        fprintf(stderr, "f%5d st%d w%d hp%d score%u bots%d left%d y%d fuel%d spd%d\n", frame, state, wave, hp, score, bots, toSpawn, y, fuel, speed);
}
static std::string outDir;
static int every = 0, frameNo = 0;
static std::vector<int> snapAt;
static long maxLinePx = 0, maxLineCalls = 0, sumLinePx = 0;

void gfx_flushAsync() {
    frameNo++;
    if (linePixels > maxLinePx) maxLinePx = linePixels;
    if (lineCalls > maxLineCalls) maxLineCalls = lineCalls;
    sumLinePx += linePixels;
    linePixels = lineCalls = 0;
    bool snap = every && frameNo % every == 0;
    for (int s : snapAt) if (s == frameNo) snap = true;
    if (!snap || outDir.empty()) return;
    char name[512];
    snprintf(name, sizeof(name), "%s/f%05d.ppm", outDir.c_str(), frameNo);
    FILE *f = fopen(name, "wb");
    fprintf(f, "P6 128 128 255\n");
    for (int y = 0; y < 128; y++) for (int x = 0; x < 128; x++) {
        uint8_t i = fb[y][x];
        uint16_t c = (flashIdx == i) ? flashCol : palBase[i];
        unsigned char px[3] = { (unsigned char)(((c >> 8) & 15) * 17), (unsigned char)(((c >> 4) & 15) * 17), (unsigned char)((c & 15) * 17) };
        fwrite(px, 1, 3, f);
    }
    fclose(f);
}

static uint8_t parseButtons(const std::string &s) {
    uint8_t b = 0;
    size_t i = 0;
    while (i < s.size()) {
        size_t j = s.find('+', i); if (j == std::string::npos) j = s.size();
        std::string t = s.substr(i, j - i);
        if (t == "A") b |= A_BUTTON; else if (t == "B") b |= B_BUTTON;
        else if (t == "UP") b |= UP_BUTTON; else if (t == "DOWN") b |= DOWN_BUTTON;
        else if (t == "LEFT") b |= LEFT_BUTTON; else if (t == "RIGHT") b |= RIGHT_BUTTON;
        else if (t == "START") b |= START_BUTTON; else if (t == "SELECT") b |= SELECT_BUTTON;
        i = j + 1;
    }
    return b;
}

// usage: sim FRAMES OUTDIR EVERY "f:BTN+BTN,f:,..." [snap,snap,...]
int main(int argc, char **argv) {
    int frames = argc > 1 ? atoi(argv[1]) : 300;
    outDir = argc > 2 ? argv[2] : "";
    every = argc > 3 ? atoi(argv[3]) : 0;
    std::vector<std::pair<int, uint8_t>> input;
    if (argc > 4) {
        std::string s = argv[4];
        size_t i = 0;
        while (i < s.size()) {
            size_t j = s.find(',', i); if (j == std::string::npos) j = s.size();
            std::string t = s.substr(i, j - i);
            size_t c = t.find(':');
            if (c != std::string::npos) input.push_back({ atoi(t.substr(0, c).c_str()), parseButtons(t.substr(c + 1)) });
            i = j + 1;
        }
    }
    if (argc > 5) {
        std::string s = argv[5];
        size_t i = 0;
        while (i < s.size()) { size_t j = s.find(',', i); if (j == std::string::npos) j = s.size(); snapAt.push_back(atoi(s.substr(i, j - i).c_str())); i = j + 1; }
    }
    extern bool vzAuto;
    if (getenv("VZ_AUTO")) vzAuto = true;
    gameSetup();
    size_t ip = 0;
    // VZ_PACE_MS: hold each frame to this many wall-clock ms, so two copies
    // linked over the stand-in radio run in step.
    int pace = getenv("VZ_PACE_MS") ? atoi(getenv("VZ_PACE_MS")) : 0;
    auto t0 = std::chrono::steady_clock::now();
    for (int f = 1; f <= frames; f++) {
        while (ip < input.size() && input[ip].first <= f) { chgame.next = input[ip].second; ip++; }
        gameLoop();
        if (pace) std::this_thread::sleep_until(t0 + std::chrono::milliseconds((long)pace * f));
    }
    fprintf(stderr, "frames %d  line px max %ld avg %ld  line calls max %ld\n", frames, maxLinePx, sumLinePx / (frames ? frames : 1), maxLineCalls);
    fprintf(stderr, "sfx:");
    for (int i = 0; i < 16; i++) fprintf(stderr, " %d", audio::lastSfx[i]);
    fprintf(stderr, "\n");
    return 0;
}
