// A PC stand-in for the parts of the CHGame library Vector Zone uses.
// Only for the test harness in this folder; the device build uses the real library.
#pragma once
#include <stdint.h>
#include <string.h>

#define A_BUTTON      (1u << 0)
#define B_BUTTON      (1u << 1)
#define UP_BUTTON     (1u << 2)
#define DOWN_BUTTON   (1u << 3)
#define LEFT_BUTTON   (1u << 4)
#define RIGHT_BUTTON  (1u << 5)
#define START_BUTTON  (1u << 6)
#define SELECT_BUTTON (1u << 7)

#define GFX_DIV2 2
#define GFX_12BPP 12

class CHGame {
public:
    void boot() {}
    void setFrameRate(uint8_t) {}
    bool nextFrame() { frameCount++; return true; }
    void pollButtons();
    bool pressed(uint8_t b) const { return (cur & b) == b; }
    bool justPressed(uint8_t b) const { return (cur & ~prev & b) != 0; }
    bool repeat(uint8_t b, uint8_t delay = 18, uint8_t rate = 5) const;
    uint32_t frameCount = 0;
    uint8_t cur = 0, prev = 0, next = 0;
    uint16_t held[8] = {};
    bool startExits = true;
};
extern CHGame chgame;

uint32_t millis();   // wall-clock ms, for LinkTest

void gfx_begin(uint8_t, uint8_t);
void gfx_wait();
void gfx_flushAsync();
void gfx_clear(uint8_t c);
void gfx_pixel(int x, int y, uint8_t c);
void gfx_hline(int x, int y, int w, uint8_t c);
void gfx_vline(int x, int y, int h, uint8_t c);
void gfx_fillRect(int x, int y, int w, int h, uint8_t c);
void gfx_rect(int x, int y, int w, int h, uint8_t c);
void gfx_line(int x0, int y0, int x1, int y1, uint8_t c);
void gfx_circle(int cx, int cy, int r, uint8_t c);
void gfx_fillCircle(int cx, int cy, int r, uint8_t c);
void gfx_dither(int x, int y, int w, int h, uint8_t c, uint8_t phase);
void gfx_setClip(int x, int y, int w, int h);
void gfx_resetClip();
int text35(int x, int y, const char *s, uint8_t c);
int text35Width(const char *s);
void text35x2(int x, int y, const char *s, uint8_t c);

namespace pal {
void init(const uint16_t *base);
void setCycling(bool);
void flash(uint8_t index, uint16_t rgb444, uint8_t frames);
void tick();
void commit();
}

namespace audio {
struct Step { uint8_t hz, endHz, ms; };
struct Effect { const Step *steps; uint8_t count, flags; };
enum : uint8_t { SOFT = 0x10, GLIDE = 0x20 };
void begin(const Effect *, uint8_t, bool on = true);
void sfx(uint8_t id);
void update();
extern int lastSfx[64];
}
#define AUDIO_STEP(hz, end, ms) { (uint8_t)(((hz) + 10) / 20), (uint8_t)(((end) + 10) / 20), (uint8_t)(((ms) + 1) / 2) }
#define AUDIO_REST(ms) { 0, 0, (uint8_t)(((ms) + 1) / 2) }
#define AUDIO_STEPS(name) static const audio::Step name[]
#define AUDIO_EFFECT(steps, flags) { steps, (uint8_t)(sizeof(steps) / sizeof((steps)[0])), (uint8_t)(flags) }

namespace save {
constexpr uint32_t magic(const char (&s)[5]) {
    return (uint32_t)s[0] | ((uint32_t)s[1] << 8) | ((uint32_t)s[2] << 16) | ((uint32_t)s[3] << 24);
}
template <class T> bool load(uint32_t, uint8_t, T &) { return false; }
template <class T> bool store(uint32_t, uint8_t, const T &) { return true; }
}
namespace dbg {
inline void begin(const char *) {}
inline void poll() {}
}
