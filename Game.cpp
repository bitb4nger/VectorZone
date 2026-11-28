// VECTOR ZONE: a Battlezone-style wireframe tank game for the CHGame.
//
// The world is a 4096-unit square that wraps at its edges. Positions are
// uint16 in 1/16 units, so the difference of two positions cast to int16 is
// always the shortest way round (the wrap is free). Headings are uint16, a
// full turn being 65536; forward is (sin h, cos h) in (x, z).
//
// Everything is integer maths. The camera space is x right, y up, z ahead;
// a point projects to (64 + x*64/z, HZ - y*64/z), a 90 degree view.
//
// Tank 0 is the player; the rest are bots, or in a link battle the other
// players, driven from the radio (Link.cpp, NetProto.h) instead of botUpdate().
#include <CHGame.h>
#include "Game.h"
#include "Tables.h"
#include "Link.h"
#include "NetProto.h"
#include <string.h>
#ifdef VZ_HOST
#include <stdio.h>
#define NETLOG(...) fprintf(stderr, __VA_ARGS__)
#else
#define NETLOG(...)
#endif

#pragma GCC optimize("O2")

// ---------------------------------------------------------------- palette
enum : uint8_t {
    C_K, C_SKY0, C_SKY1, C_SKY2, C_HAZE, C_PINK, C_PINKD, C_CYAN,
    C_CYAND, C_SUNY, C_SUNO, C_SUNP, C_WHITE, C_RED, C_GREEN, C_MTN
};
static const uint16_t PALETTE[16] = {
    0x000, 0x103, 0x215, 0x427, 0x849, 0xF2B, 0x615, 0x3EF,
    0x157, 0xFE4, 0xF93, 0xF4A, 0xFFF, 0xF31, 0x5F6, 0x306
};

// ----------------------------------------------------------------- sounds
AUDIO_STEPS(S_SHOOT) = { AUDIO_STEP(1800, 260, 110) };
AUDIO_STEPS(S_BOOM)  = { AUDIO_STEP(420, 60, 260), AUDIO_STEP(140, 40, 220) };
AUDIO_STEPS(S_HURT)  = { AUDIO_STEP(240, 80, 140), AUDIO_REST(30), AUDIO_STEP(180, 60, 160) };
AUDIO_STEPS(S_JET)   = { AUDIO_STEP(80, 140, 70) };
AUDIO_STEPS(S_PICK)  = { AUDIO_STEP(900, 1600, 60), AUDIO_STEP(1600, 2600, 70) };
AUDIO_STEPS(S_BUY)   = { AUDIO_STEP(1300, 0, 40), AUDIO_REST(20), AUDIO_STEP(1960, 0, 70) };
AUDIO_STEPS(S_PING)  = { AUDIO_STEP(1500, 0, 24) };
AUDIO_STEPS(S_WAVE)  = { AUDIO_STEP(660, 0, 90), AUDIO_STEP(880, 0, 90), AUDIO_STEP(1320, 0, 180) };
AUDIO_STEPS(S_LAND)  = { AUDIO_STEP(120, 50, 70) };
AUDIO_STEPS(S_NOPE)  = { AUDIO_STEP(200, 0, 80) };
AUDIO_STEPS(S_EFIRE) = { AUDIO_STEP(700, 180, 120) };
AUDIO_STEPS(S_BUMP)  = { AUDIO_STEP(90, 0, 40) };
AUDIO_STEPS(S_MOVE)  = { AUDIO_STEP(900, 0, 16) };
AUDIO_STEPS(S_JOIN)  = { AUDIO_STEP(1200, 0, 40), AUDIO_STEP(1800, 0, 60) };
enum { SFX_SHOOT, SFX_BOOM, SFX_HURT, SFX_JET, SFX_PICK, SFX_BUY, SFX_PING,
       SFX_WAVE, SFX_LAND, SFX_NOPE, SFX_EFIRE, SFX_BUMP, SFX_MOVE, SFX_JOIN };
static const audio::Effect SOUNDS[] = {
    AUDIO_EFFECT(S_SHOOT, 6), AUDIO_EFFECT(S_BOOM, 9), AUDIO_EFFECT(S_HURT, 10),
    AUDIO_EFFECT(S_JET, 1 | audio::SOFT), AUDIO_EFFECT(S_PICK, 8), AUDIO_EFFECT(S_BUY, 8),
    AUDIO_EFFECT(S_PING, 2 | audio::SOFT), AUDIO_EFFECT(S_WAVE, 11), AUDIO_EFFECT(S_LAND, 3),
    AUDIO_EFFECT(S_NOPE, 4), AUDIO_EFFECT(S_EFIRE, 5), AUDIO_EFFECT(S_BUMP, 2),
    AUDIO_EFFECT(S_MOVE, 3 | audio::SOFT), AUDIO_EFFECT(S_JOIN, 6),
};

// ------------------------------------------------------------------- save
struct SaveData { uint32_t hi; uint8_t bestWave, pad[3]; };
static const uint32_t MAGIC = save::magic("VZNE");
static SaveData saved;
static bool saveDirty;

// ------------------------------------------------------------------- maths
typedef uint16_t wpos;
#define SUB 16
static inline int16_t wd(wpos a, wpos b) { return (int16_t)(uint16_t)(a - b); }
static inline int32_t iabs(int32_t v) { return v < 0 ? -v : v; }
static inline int32_t vmin(int32_t a, int32_t b) { return a < b ? a : b; }
static inline int32_t vmax(int32_t a, int32_t b) { return a > b ? a : b; }

static inline int16_t sin1k(uint16_t a) {
    a &= 1023;
    uint16_t q = a & 255;
    switch (a >> 8) {
        case 0: return SINQ[q];
        case 1: return SINQ[256 - q];
        case 2: return -SINQ[q];
        default: return -SINQ[256 - q];
    }
}
static inline int32_t isinH(uint16_t h) { return sin1k(h >> 6); }
static inline int32_t icosH(uint16_t h) { return sin1k((uint16_t)((h >> 6) + 256)); }

// The heading that points along (x, z): 0 = +z, 16384 = +x.
static uint16_t atan2H(int32_t x, int32_t z) {
    if (x == 0 && z == 0) return 0;
    int32_t ax = iabs(x), az = iabs(z);
    uint16_t a;
    if (ax <= az) a = ATANT[(ax * 64 + az / 2) / az];
    else a = (uint16_t)(16384 - ATANT[(az * 64 + ax / 2) / ax]);
    if (z < 0) a = (uint16_t)(32768 - a);
    if (x < 0) a = (uint16_t)(0 - a);
    return a;
}
// Distance, within about 7%.
static int32_t idist(int32_t x, int32_t z) {
    x = iabs(x); z = iabs(z);
    if (x < z) { int32_t t = x; x = z; z = t; }
    return x + ((z * 3) >> 3);
}

static uint32_t rngState = 0x1234567;
static uint32_t rnd() {
    rngState ^= rngState << 13; rngState ^= rngState >> 17; rngState ^= rngState << 5;
    return rngState;
}
static int32_t rndRange(int32_t lo, int32_t hi) { return lo + (int32_t)(rnd() % (uint32_t)(hi - lo)); }

// ------------------------------------------------------------------ models
struct Model { const int8_t *v; uint8_t nv; const uint8_t *e; uint8_t ne; };
#define MODEL(V, E) { V, sizeof(V) / 3, E, sizeof(E) / 2 }

static const int8_t V_TANK[] = {
    -15,0,-24, 15,0,-24, 15,0,24, -15,0,24,
    -13,10,-20, 13,10,-20, 13,10,14, -13,10,14,
    -7,10,-10, 7,10,-10, 7,10,6, -7,10,6,
    -5,18,-8, 5,18,-8, 5,18,3, -5,18,3,
    0,14,6, 0,14,38 };
static const uint8_t E_TANK[] = {
    0,1, 1,2, 2,3, 3,0, 4,5, 5,6, 6,7, 7,4, 0,4, 1,5, 2,6, 3,7,
    8,9, 9,10, 10,11, 11,8, 8,12, 9,13, 10,14, 11,15, 12,13, 13,14, 14,15, 15,12, 16,17 };
static const int8_t V_UFO[] = {
    22,0,0, 16,0,16, 0,0,22, -16,0,16, -22,0,0, -16,0,-16, 0,0,-22, 16,0,-16,
    8,7,0, 0,7,8, -8,7,0, 0,7,-8, 0,-6,0 };
static const uint8_t E_UFO[] = {
    0,1, 1,2, 2,3, 3,4, 4,5, 5,6, 6,7, 7,0, 0,8, 2,9, 4,10, 6,11,
    8,9, 9,10, 10,11, 11,8, 0,12, 2,12, 4,12, 6,12 };
static const int8_t V_PYR[] = { -30,0,-30, 30,0,-30, 30,0,30, -30,0,30, 0,50,0 };
static const uint8_t E_PYR[] = { 0,1, 1,2, 2,3, 3,0, 0,4, 1,4, 2,4, 3,4 };
static const int8_t V_CUBE[] = {
    -24,0,-24, 24,0,-24, 24,0,24, -24,0,24, -24,48,-24, 24,48,-24, 24,48,24, -24,48,24 };
static const uint8_t E_CUBE[] = { 0,1, 1,2, 2,3, 3,0, 4,5, 5,6, 6,7, 7,4, 0,4, 1,5, 2,6, 3,7 };
static const int8_t V_COL[] = {
    -14,0,-14, 14,0,-14, 14,0,14, -14,0,14,
    10,4,0, 5,4,9, -5,4,9, -10,4,0, -5,4,-9, 5,4,-9,
    10,72,0, 5,72,9, -5,72,9, -10,72,0, -5,72,-9, 5,72,-9,
    -14,80,-14, 14,80,-14, 14,80,14, -14,80,14 };
static const uint8_t E_COL[] = {
    0,1, 1,2, 2,3, 3,0, 4,5, 5,6, 6,7, 7,8, 8,9, 9,4,
    10,11, 11,12, 12,13, 13,14, 14,15, 15,10, 4,10, 5,11, 6,12, 7,13, 8,14, 9,15,
    16,17, 17,18, 18,19, 19,16 };
static const int8_t V_PALM[] = {
    0,0,0, 3,28,0, 8,56,2, 12,82,4,
    30,88,4, 46,70,4, 18,88,21, 23,70,36, -3,88,15, -16,70,24, -3,88,-7, -16,70,-16, 18,88,-13, 23,70,-28 };
static const uint8_t E_PALM[] = {
    0,1, 1,2, 2,3, 3,4, 4,5, 3,6, 6,7, 3,8, 8,9, 3,10, 10,11, 3,12, 12,13 };
static const int8_t V_OCTA[] = { 0,14,0, 0,-14,0, 12,0,0, -12,0,0, 0,0,12, 0,0,-12 };
static const uint8_t E_OCTA[] = { 0,2, 0,3, 0,4, 0,5, 1,2, 1,3, 1,4, 1,5, 2,4, 4,3, 3,5, 5,2 };

static const Model M_TANK = MODEL(V_TANK, E_TANK);
static const Model M_UFO  = MODEL(V_UFO, E_UFO);
static const Model M_PYR  = MODEL(V_PYR, E_PYR);
static const Model M_CUBE = MODEL(V_CUBE, E_CUBE);
static const Model M_COL  = MODEL(V_COL, E_COL);
static const Model M_PALM = MODEL(V_PALM, E_PALM);
static const Model M_OCTA = MODEL(V_OCTA, E_OCTA);

// ------------------------------------------------------------------ world
enum { O_PYR, O_CUBE, O_COL, O_PALM };
struct ObstInfo { const Model *m; uint8_t radius, height, col; };
static const ObstInfo OBST[4] = {
    { &M_PYR, 30, 50, C_CYAN }, { &M_CUBE, 26, 48, C_CYAN },
    { &M_COL, 12, 84, C_WHITE }, { &M_PALM, 6, 90, C_PINK } };

enum { K_PLAYER, K_TANK, K_HEAVY, K_UFO };
struct KindInfo { int16_t speed, turn, pref, minr, fire, tol; uint8_t hp, scale8, radius, col; uint16_t pts; };
static const KindInfo KINDS[4] = {
    {  0,   0,   0,   0,  0,    0, 3, 8, 22, C_CYAN,  0 },
    { 42, 300, 520, 260, 96,  900, 1, 8, 22, C_RED,  100 },     // tank speeds 25% down (Nov 27):
    { 30, 200, 600, 300, 80,  800, 3, 11, 28, C_SUNO, 250 },     // "not a racing game"
    { 120, 900, 0, 0, 0, 0, 1, 8, 24, C_WHITE, 500 },
};

struct Tank {
    wpos x, z; uint16_t yaw; int16_t y, vy, speed, turnv;
    int8_t hp; uint8_t kind, alive, cool, timer, mode; uint16_t aux, life;
};
#define MAXT 6
static Tank tk[MAXT];

struct Shot { wpos x, z; int16_t y, vx, vz; uint8_t life, owner, id; };
#define MAXS 14
static Shot shots[MAXS];

struct Obst { wpos x, z; uint8_t type, yaw; };
#define NOBS 40
static Obst obs[NOBS];

enum { P_REPAIR, P_RAPID, P_SHIELD, P_OVER };
static const char *const PICK_NAME[4] = { "+REPAIR", "RAPID FIRE", "SHIELD", "OVERDRIVE" };
struct Pick { wpos x, z; uint8_t type; uint16_t life; };
#define MAXP 2
static Pick picks[MAXP];

struct Frag { wpos x, z; int16_t y, vx, vy, vz, hx, hy, hz; uint8_t life, col; };
#define MAXF 24
static Frag frags[MAXF];

// ------------------------------------------------------------------ state
enum { ST_TITLE, ST_PLAY, ST_CLEAR, ST_SHOP, ST_DEAD, ST_OVER, ST_LINK, ST_PAUSE, ST_VS, ST_VSEND };
static bool vsMode;                     // a link battle: the other tanks are players on the radio
static uint8_t state, menuSel, shopSel;
static uint16_t stateT;
static uint32_t score, credits;
static uint8_t wave, toSpawn, spawnT;
static int16_t fuel, fuelMax;
static uint16_t rapidT, shieldT, overT, pickT, msgT, bannerT;
static uint8_t shieldHits;
static const char *msg;
static uint8_t msgCol;
static uint8_t shakeT, shakeA, crackT, hurtT;
static uint32_t crackSeed;
static bool newHi;
static uint16_t frame;

enum { U_ARMOR, U_CANNON, U_TWIN, U_JETS, U_TREADS, U_REPAIR, U_COUNT };
static uint8_t upl[U_COUNT];
static const char *const UP_NAME[U_COUNT] = { "ARMOR", "CANNON", "TWIN SHOT", "JUMP JETS", "TREADS", "REPAIR" };
static const char *const UP_DESC[U_COUNT] = {
    "+1 MAX ARMOR", "FASTER RELOAD", "TWO SHELLS AT ONCE", "MORE JET FUEL", "FASTER TANK", "FIX ALL ARMOR" };
static const uint8_t UP_MAX[U_COUNT] = { 3, 3, 1, 3, 2, 0 };
static const uint16_t UP_COST[U_COUNT][3] = {
    { 250, 400, 600 }, { 300, 500, 700 }, { 900, 0, 0 }, { 250, 400, 550 }, { 300, 500, 0 }, { 150, 0, 0 } };

static int8_t hpMax() { return (int8_t)(3 + upl[U_ARMOR]); }
static uint8_t reload() { static const uint8_t R[4] = { 15, 11, 8, 6 }; uint8_t r = R[upl[U_CANNON]]; return rapidT ? (uint8_t)(r / 2) : r; }
static int16_t topSpeed() { return (int16_t)(72 + 12 * upl[U_TREADS]); }   // was 96 + 16: 25% slower

// ------------------------------------------------------------------ camera
struct CV { int32_t x, y, z; };
#define NEARZ (8 * SUB)
#define FARZ (1600 * SUB)
#define FADEZ (170 * SUB)
#define HZ 60
#define FOCAL 64
static wpos camX, camZ;
static uint16_t camH;
static int32_t camS, camC, camEye;
static int8_t shakeX, shakeY;

static void setCamera(wpos x, wpos z, uint16_t h, int32_t eye) {
    camX = x; camZ = z; camH = h; camEye = eye;
    camS = isinH(h); camC = icosH(h);
}
static inline void toCam(int32_t dx, int32_t dy, int32_t dz, CV &o) {
    o.x = (dx * camC - dz * camS) >> 14;
    o.z = (dx * camS + dz * camC) >> 14;
    o.y = dy;
}

// Clip a screen line to the panel and draw it.
static inline uint8_t outcode(int32_t x, int32_t y) {
    uint8_t c = 0;
    if (x < 0) c |= 1; else if (x > 127) c |= 2;
    if (y < 0) c |= 4; else if (y > 127) c |= 8;
    return c;
}
static void line2(int32_t x0, int32_t y0, int32_t x1, int32_t y1, uint8_t col) {
    uint8_t c0 = outcode(x0, y0), c1 = outcode(x1, y1);
    for (uint8_t i = 0; i < 6; i++) {
        if (!(c0 | c1)) { gfx_line(x0, y0, x1, y1, col); return; }
        if (c0 & c1) return;
        uint8_t c = c0 ? c0 : c1;
        int32_t x, y;
        if (c & 8)      { x = x0 + (x1 - x0) * (127 - y0) / (y1 - y0); y = 127; }
        else if (c & 4) { x = x0 + (x1 - x0) * (0 - y0) / (y1 - y0);   y = 0; }
        else if (c & 2) { y = y0 + (y1 - y0) * (127 - x0) / (x1 - x0); x = 127; }
        else            { y = y0 + (y1 - y0) * (0 - x0) / (x1 - x0);   x = 0; }
        if (c == c0) { x0 = x; y0 = y; c0 = outcode(x0, y0); }
        else         { x1 = x; y1 = y; c1 = outcode(x1, y1); }
    }
}
static inline void cutZ(CV &a, const CV &b, int32_t z) {
    int32_t dz = b.z - a.z;
    a.x += (int32_t)((int64_t)(b.x - a.x) * (z - a.z) / dz);
    a.y += (int32_t)((int64_t)(b.y - a.y) * (z - a.z) / dz);
    a.z = z;
}
static inline void project(const CV &p, int32_t &sx, int32_t &sy) {
    sx = 64 + shakeX + p.x * FOCAL / p.z;
    sy = HZ + shakeY - p.y * FOCAL / p.z;
}
// A 3D segment in camera space: clipped to the near and far planes.
static void seg3(CV a, CV b, uint8_t col) {
    if (a.z < NEARZ && b.z < NEARZ) return;
    if (a.z > FARZ && b.z > FARZ) return;
    if (a.z < NEARZ) cutZ(a, b, NEARZ); else if (b.z < NEARZ) cutZ(b, a, NEARZ);
    if (a.z > FARZ) cutZ(a, b, FARZ); else if (b.z > FARZ) cutZ(b, a, FARZ);
    int32_t x0, y0, x1, y1;
    project(a, x0, y0); project(b, x1, y1);
    line2(x0, y0, x1, y1, col);
}
// The same, in one colour near and another past FADEZ.
// farCol 0: the line stops at FADEZ (every other grid line, so the far grid
// thins out instead of crowding into a shimmering band at the horizon).
static void seg3fade(CV a, CV b, uint8_t nearCol, uint8_t farCol) {
    if (a.z > b.z) { CV t = a; a = b; b = t; }
    if (b.z <= FADEZ) { seg3(a, b, nearCol); return; }
    if (a.z >= FADEZ) { if (farCol) seg3(a, b, farCol); return; }
    CV m = a; cutZ(m, b, FADEZ);
    seg3(a, m, nearCol);
    if (farCol) seg3(m, b, farCol);
}

static CV cvBuf[24];
static void drawModel(const Model &m, wpos x, wpos z, int32_t y, uint16_t yaw, uint8_t scale8, uint8_t col) {
    CV c;
    toCam(wd(x, camX), 0, wd(z, camZ), c);
    const int32_t rad = 70 * SUB;
    if (c.z < -rad || c.z > FARZ + rad) return;
    if (c.x > c.z + rad || -c.x > c.z + rad) return;
    uint16_t r = (uint16_t)(yaw - camH);
    int32_t sr = isinH(r), cr = icosH(r), k = scale8 * 2;
    const int8_t *v = m.v;
    for (uint8_t i = 0; i < m.nv; i++, v += 3) {
        int32_t lx = v[0] * k, ly = v[1] * k, lz = v[2] * k;
        cvBuf[i].x = c.x + ((lx * cr + lz * sr) >> 14);
        cvBuf[i].z = c.z + ((lz * cr - lx * sr) >> 14);
        cvBuf[i].y = y + ly - camEye;
    }
    const uint8_t *e = m.e;
    for (uint8_t i = 0; i < m.ne; i++, e += 2) seg3(cvBuf[e[0]], cvBuf[e[1]], col);
}

// ---------------------------------------------------------- the backdrop
static const uint16_t SUN_AZ = 0;           // the sun sits due "north"
static uint8_t skyAt(int y) {
    if (y < 17) return C_SKY0;
    if (y < 33) return C_SKY1;
    if (y < 47) return C_SKY2;
    return C_HAZE;
}
static void drawSky() {
    gfx_fillRect(0, 0, 128, 17, C_SKY0);
    gfx_fillRect(0, 17, 128, 16, C_SKY1);
    gfx_fillRect(0, 33, 128, 14, C_SKY2);
    gfx_fillRect(0, 47, 128, HZ - 47, C_HAZE);
    gfx_dither(0, 15, 128, 2, C_SKY1, 0);
    gfx_dither(0, 31, 128, 2, C_SKY2, 1);
    gfx_dither(0, 45, 128, 2, C_HAZE, 0);
    uint16_t base = camH >> 6;
    for (uint8_t i = 0; i < 28; i++) {
        int16_t rel = (int16_t)((STAR_AZ[i] - base) & 1023);
        if (rel > 512) rel -= 1024;
        int16_t x = 64 + rel / 2;
        if (x >= 0 && x < 128) gfx_pixel(x, STAR_Y[i], (i & 3) ? C_HAZE : C_WHITE);
    }
    // The sun: three bands and the stripes that cut its lower half.
    int16_t rel = (int16_t)((SUN_AZ - base) & 1023);
    if (rel > 512) rel -= 1024;
    int16_t sx = 64 + rel / 2 + shakeX, cy = HZ - 2;
    const int16_t R = 26;
    if (sx > -R && sx < 128 + R) {
        gfx_setClip(0, 0, 128, cy - 16);          gfx_fillCircle(sx, cy, R, C_SUNY);
        gfx_setClip(0, cy - 16, 128, 8);          gfx_fillCircle(sx, cy, R, C_SUNO);
        gfx_setClip(0, cy - 8, 128, HZ - (cy - 8)); gfx_fillCircle(sx, cy, R, C_SUNP);
        gfx_resetClip();
        static const int8_t SY[5] = { 3, 6, 10, 14, 19 };
        static const int8_t SH[5] = { 2, 2, 1, 1, 1 };
        for (uint8_t i = 0; i < 5; i++) {
            int y = HZ - SY[i];
            gfx_fillRect(sx - R, y, 2 * R + 1, SH[i], skyAt(y));
        }
    }
    // Mountains at infinity.
    for (int x = 0; x < 128; x++) {
        uint8_t h = MOUNT[(uint8_t)((base + (x - 64) * 2) >> 2)];
        gfx_vline(x, HZ - h, h, C_MTN);
        gfx_pixel(x, HZ - h, C_PINKD);
    }
    gfx_fillRect(0, HZ + 1, 128, 127 - HZ, C_K);
    gfx_hline(0, HZ, 128, C_PINK);
}
static void drawGrid() {
    const int32_t GS = 24 * SUB, R = 408 * SUB;
    int32_t ox = camX % GS, oz = camZ % GS, y = -camEye;
    int32_t cx = camX / GS, cz = camZ / GS;   // which line is which, so the thinning does not flicker
    CV a, b;
    for (int8_t k = -17; k <= 17; k++) {
        int32_t lx = k * GS - ox;
        toCam(lx, y, -R, a); toCam(lx, y, R, b);
        seg3fade(a, b, C_PINK, ((cx + k) & 1) ? 0 : C_PINKD);
        int32_t lz = k * GS - oz;
        toCam(-R, y, lz, a); toCam(R, y, lz, b);
        seg3fade(a, b, C_PINK, ((cz + k) & 1) ? 0 : C_PINKD);
    }
}

// ------------------------------------------------------------- world gen
static void makeWorld() {
    rngState = 0xC0FFEE11u;
    for (uint8_t i = 0; i < NOBS; i++) {
        Obst &o = obs[i];
        for (;;) {
            o.x = (wpos)rnd(); o.z = (wpos)rnd();
            if (idist(wd(o.x, 0), wd(o.z, 0)) < 220 * SUB) continue;
            bool ok = true;
            for (uint8_t j = 0; j < i && ok; j++)
                if (idist(wd(o.x, obs[j].x), wd(o.z, obs[j].z)) < 110 * SUB) ok = false;
            if (ok) break;
        }
        uint8_t r = rnd() % 20;
        o.type = r < 7 ? O_PYR : r < 12 ? O_CUBE : r < 16 ? O_COL : O_PALM;
        o.yaw = o.type == O_CUBE ? 0 : (uint8_t)rnd();
    }
    // A palm grove and a colonnade near the start, for the look.
    static const int16_t FX[6][3] = { { 160, 300, O_PALM }, { 200, 330, O_PALM }, { 130, 350, O_PALM },
                                      { -260, 260, O_COL }, { -260, 360, O_COL }, { -260, 460, O_COL } };
    for (uint8_t i = 0; i < 6; i++) {
        obs[i].x = (wpos)(FX[i][0] * SUB); obs[i].z = (wpos)(FX[i][1] * SUB);
        obs[i].type = (uint8_t)FX[i][2]; obs[i].yaw = (uint8_t)(i * 40);
    }
    rngState = 0x9E3779B9u ^ frame;
}

// Floor height under a point (cube tops can be stood on), in subunits.
static int16_t groundAt(wpos x, wpos z) {
    for (uint8_t i = 0; i < NOBS; i++) {
        if (obs[i].type != O_CUBE) continue;
        if (iabs(wd(x, obs[i].x)) < 24 * SUB && iabs(wd(z, obs[i].z)) < 24 * SUB) return 48 * SUB;
    }
    return 0;
}
// Whether a tank of this radius at this height would sit inside something.
static bool blocked(wpos x, wpos z, int16_t y, int16_t radius, uint8_t self) {
    for (uint8_t i = 0; i < NOBS; i++) {
        const ObstInfo &oi = OBST[obs[i].type];
        if (y >= oi.height * SUB) continue;
        int32_t dx = wd(x, obs[i].x) >> 4, dz = wd(z, obs[i].z) >> 4, r = oi.radius + radius;
        if (iabs(dx) >= r || iabs(dz) >= r) continue;
        if (obs[i].type == O_CUBE || dx * dx + dz * dz < r * r) return true;
    }
    for (uint8_t i = 0; i < MAXT; i++) {
        if (i == self || !tk[i].alive || tk[i].kind == K_UFO) continue;
        if (iabs(y - tk[i].y) > 22 * SUB) continue;
        int32_t dx = wd(x, tk[i].x) >> 4, dz = wd(z, tk[i].z) >> 4, r = radius + KINDS[tk[i].kind].radius;
        if (dx * dx + dz * dz < r * r) return true;
    }
    return false;
}
// Move a tank along its heading; false if it ran into something.
static bool moveTank(uint8_t i) {
    Tank &t = tk[i];
    if (!t.speed) return true;
    wpos nx = (wpos)(t.x + ((t.speed * isinH(t.yaw)) >> 14));
    wpos nz = (wpos)(t.z + ((t.speed * icosH(t.yaw)) >> 14));
    int16_t r = KINDS[t.kind].radius;
    if (!blocked(nx, nz, t.y, r, i)) { t.x = nx; t.z = nz; return true; }
    // Slide along whichever axis is free.
    if (!blocked(nx, t.z, t.y, r, i)) { t.x = nx; t.speed = (int16_t)(t.speed * 3 / 4); return true; }
    if (!blocked(t.x, nz, t.y, r, i)) { t.z = nz; t.speed = (int16_t)(t.speed * 3 / 4); return true; }
    return false;
}

// ------------------------------------------------------------ effects
static void shake(uint8_t frames, uint8_t amp) { if (amp >= shakeA || !shakeT) { shakeT = frames; shakeA = amp; } }
static void say(const char *s, uint8_t col, uint16_t frames) { msg = s; msgCol = col; msgT = frames; }

static Frag *newFrag() {
    uint8_t best = 0;
    for (uint8_t i = 0; i < MAXF; i++) {
        if (!frags[i].life) return &frags[i];
        if (frags[i].life < frags[best].life) best = i;
    }
    return &frags[best];
}
static void sparks(wpos x, wpos z, int16_t y, uint8_t col, uint8_t n) {
    for (uint8_t i = 0; i < n; i++) {
        Frag &f = *newFrag();
        f.x = x; f.z = z; f.y = y;
        f.vx = (int16_t)rndRange(-40, 40); f.vz = (int16_t)rndRange(-40, 40); f.vy = (int16_t)rndRange(10, 60);
        f.hx = (int16_t)rndRange(-24, 24); f.hy = (int16_t)rndRange(-24, 24); f.hz = (int16_t)rndRange(-24, 24);
        f.life = (uint8_t)rndRange(8, 16); f.col = col;
    }
}
// Break a model into its edges and throw them.
static void shatter(const Model &m, wpos x, wpos z, int16_t y, uint16_t yaw, uint8_t scale8, uint8_t col) {
    int32_t s = isinH(yaw), c = icosH(yaw), k = scale8 * 2;
    uint8_t step = m.ne > 12 ? 2 : 1;
    for (uint8_t i = 0; i < m.ne; i += step) {
        const int8_t *a = m.v + m.e[2 * i] * 3, *b = m.v + m.e[2 * i + 1] * 3;
        int32_t ax = ((a[0] * c + a[2] * s) >> 14) * k, az = ((a[2] * c - a[0] * s) >> 14) * k;
        int32_t bx = ((b[0] * c + b[2] * s) >> 14) * k, bz = ((b[2] * c - b[0] * s) >> 14) * k;
        int32_t ay = a[1] * k, by = b[1] * k;
        Frag &f = *newFrag();
        int32_t mx = (ax + bx) / 2, my = (ay + by) / 2, mz = (az + bz) / 2;
        f.x = (wpos)(x + mx); f.z = (wpos)(z + mz); f.y = (int16_t)(y + my);
        f.hx = (int16_t)((bx - ax) / 2); f.hy = (int16_t)((by - ay) / 2); f.hz = (int16_t)((bz - az) / 2);
        f.vx = (int16_t)(mx / 6 + rndRange(-20, 20)); f.vz = (int16_t)(mz / 6 + rndRange(-20, 20));
        f.vy = (int16_t)rndRange(40, 100);
        f.life = (uint8_t)rndRange(40, 70); f.col = col;
    }
}
static void updateFrags() {
    for (uint8_t i = 0; i < MAXF; i++) {
        Frag &f = frags[i];
        if (!f.life) continue;
        f.life--;
        f.x = (wpos)(f.x + f.vx); f.z = (wpos)(f.z + f.vz); f.y = (int16_t)(f.y + f.vy); f.vy -= 5;
        if (f.y < 0) { f.y = 0; f.vy = (int16_t)(-f.vy / 3); f.vx = (int16_t)(f.vx / 2); f.vz = (int16_t)(f.vz / 2); }
        int16_t hx = f.hx; f.hx = (int16_t)(f.hx - f.hz / 6); f.hz = (int16_t)(f.hz + hx / 6);
    }
}

// --------------------------------------------------------------- the waves
static uint8_t waveTotal(uint8_t w) { return (uint8_t)(2 + w + w / 3); }
static uint8_t waveConcurrent(uint8_t w) { return (uint8_t)vmin(1 + (w + 1) / 2, 4); }
static uint8_t botsAlive(bool countUfo) {
    uint8_t n = 0;
    for (uint8_t i = 1; i < MAXT; i++) if (tk[i].alive && (countUfo || tk[i].kind != K_UFO)) n++;
    return n;
}
static bool spawnBot(uint8_t kind) {
    for (uint8_t i = 1; i < MAXT; i++) {
        if (tk[i].alive) continue;
        Tank &b = tk[i];
        const Tank &p = tk[0];
        for (uint8_t tries = 0; tries < 12; tries++) {
            uint16_t a = (uint16_t)rnd();
            int32_t d = rndRange(kind == K_UFO ? 600 : 900, kind == K_UFO ? 900 : 1300) * SUB;
            b.x = (wpos)(p.x + ((d * isinH(a)) >> 14));
            b.z = (wpos)(p.z + ((d * icosH(a)) >> 14));
            if (kind == K_UFO || !blocked(b.x, b.z, 0, 40, i)) break;
        }
        const KindInfo &ki = KINDS[kind];
        b.kind = kind; b.alive = 1;
        b.hp = (int8_t)(ki.hp + (kind == K_HEAVY ? wave / 5 : 0));
        b.yaw = atan2H(wd(p.x, b.x), wd(p.z, b.z));
        b.y = kind == K_UFO ? 44 * SUB : 0; b.vy = 0;
        b.speed = 0; b.turnv = 0; b.cool = (uint8_t)rndRange(40, 90);
        b.timer = 0; b.mode = rnd() & 1; b.aux = b.yaw; b.life = 0;
        return true;
    }
    return false;
}
static void startWave() {
    wave++;
    toSpawn = waveTotal(wave);
    spawnT = 45;
    bannerT = 60;
    audio::sfx(SFX_WAVE);
}

static void fireShot(const Tank &t, int16_t sideOff, uint8_t owner, uint8_t id = 0) {
    for (uint8_t i = 0; i < MAXS; i++) {
        Shot &s = shots[i];
        if (s.life) continue;
        int32_t sn = isinH(t.yaw), cs = icosH(t.yaw);
        int32_t fwd = 30 * SUB, side = sideOff * SUB;
        s.x = (wpos)(t.x + ((fwd * sn + side * cs) >> 14));
        s.z = (wpos)(t.z + ((fwd * cs - side * sn) >> 14));
        s.y = (int16_t)(t.y + 14 * SUB);
        bool fast = owner == 0 || vsMode;    // players' shells (bots' are slower)
        int32_t spd = fast ? 40 * SUB : 22 * SUB;
        s.vx = (int16_t)((spd * sn) >> 14); s.vz = (int16_t)((spd * cs) >> 14);
        s.life = fast ? 34 : 52;
        s.owner = owner; s.id = id;
        return;
    }
}

static void killBot(uint8_t i) {
    Tank &b = tk[i];
    const KindInfo &ki = KINDS[b.kind];
    b.alive = 0;
    shatter(b.kind == K_UFO ? M_UFO : M_TANK, b.x, b.z, b.y, b.yaw, ki.scale8, ki.col);
    sparks(b.x, b.z, (int16_t)(b.y + 10 * SUB), C_SUNY, 6);
    uint32_t pts = ki.pts + (uint32_t)(wave - 1) * 10;
    score += pts; credits += pts;
    audio::sfx(SFX_BOOM);
    pal::flash(C_HAZE, 0xF8C, 4);
    int32_t d = idist(wd(b.x, tk[0].x), wd(b.z, tk[0].z)) >> 4;
    if (d < 500) shake(6, 2);
}
static void vsHurt(uint8_t owner, uint8_t shotId);
static void hurtPlayer(uint8_t owner = 0, uint8_t shotId = 0) {
    if (vsMode) { vsHurt(owner, shotId); return; }
    if (shieldT && shieldHits) {
        shieldHits--; if (!shieldHits) shieldT = 0;
        audio::sfx(SFX_PING);
        pal::flash(C_HAZE, 0x3EF, 4);
        return;
    }
    Tank &p = tk[0];
    p.hp--;
    audio::sfx(SFX_HURT);
    pal::flash(C_HAZE, 0xF31, 8);
    shake(12, 4);
    crackT = 20; crackSeed = rnd(); hurtT = 12;
    if (p.hp <= 0) {
        p.alive = 0;
        state = ST_DEAD; stateT = 0;
        crackT = 255;
        shake(25, 5);
        audio::sfx(SFX_BOOM);
    }
}

static void updateShots() {
    for (uint8_t i = 0; i < MAXS; i++) {
        Shot &s = shots[i];
        if (!s.life) continue;
        s.life--;
        uint8_t steps = s.owner == 0 ? 4 : 2;
        for (uint8_t st = 0; st < steps && s.life; st++) {
            s.x = (wpos)(s.x + s.vx / steps); s.z = (wpos)(s.z + s.vz / steps);
            for (uint8_t o = 0; o < NOBS; o++) {
                const ObstInfo &oi = OBST[obs[o].type];
                if (s.y >= oi.height * SUB) continue;
                int32_t dx = wd(s.x, obs[o].x) >> 4, dz = wd(s.z, obs[o].z) >> 4, r = oi.radius;
                if (iabs(dx) < r && iabs(dz) < r && (obs[o].type == O_CUBE || dx * dx + dz * dz < r * r)) {
                    sparks(s.x, s.z, s.y, s.owner ? C_RED : C_SUNY, 3);
                    s.life = 0; break;
                }
            }
            if (!s.life) break;
            for (uint8_t t = 0; t < MAXT; t++) {
                Tank &k = tk[t];
                if (!k.alive) continue;
                if ((s.owner == 0) == (t == 0)) continue;     // link battle too: others' shells only touch me
                const KindInfo &ki = KINDS[k.kind];
                int32_t dy = s.y - k.y;
                if (dy < -4 * SUB || dy > (k.kind == K_UFO ? 14 : 24) * SUB) continue;
                int32_t dx = wd(s.x, k.x) >> 4, dz = wd(s.z, k.z) >> 4, r = ki.radius;
                if (dx * dx + dz * dz >= r * r) continue;
                s.life = 0;
                if (t == 0) hurtPlayer(s.owner, s.id);
                else if (vsMode) { sparks(s.x, s.z, s.y, C_SUNY, 3); audio::sfx(SFX_BUMP); }   // their handheld decides
                else {
                    sparks(s.x, s.z, s.y, C_SUNY, 3);
                    if (--k.hp <= 0) killBot(t);
                    else { audio::sfx(SFX_BUMP); k.timer = 20; k.aux = (uint16_t)(k.yaw + 20000); }
                }
                break;
            }
        }
    }
}

static void botUpdate(uint8_t i) {
    Tank &b = tk[i];
    const Tank &p = tk[0];
    const KindInfo &ki = KINDS[b.kind];
    int32_t dx = wd(p.x, b.x), dz = wd(p.z, b.z);
    int32_t dist = idist(dx, dz) >> 4;
    if (b.kind == K_UFO) {
        // Zips about near the player, bobbing. Only a jumping tank can hit it.
        b.life++;
        if (!b.timer) { b.timer = (uint8_t)rndRange(30, 70); b.aux = dist > 800 ? atan2H(dx, dz) : (uint16_t)rnd(); }
        b.timer--;
        int16_t err = (int16_t)(b.aux - b.yaw);
        b.yaw = (uint16_t)(b.yaw + vmax(-ki.turn, vmin(ki.turn, err)));
        b.speed = ki.speed;
        b.x = (wpos)(b.x + ((b.speed * isinH(b.yaw)) >> 14));
        b.z = (wpos)(b.z + ((b.speed * icosH(b.yaw)) >> 14));
        b.y = (int16_t)(44 * SUB + ((isinH((uint16_t)(b.life * 900)) * 6 * SUB) >> 14));
        if (b.life > 900) b.alive = 0;
        return;
    }
    // Aim where the player will be when the shell arrives (later waves).
    int32_t tx = dx, tz = dz;
    if (wave >= 3 && p.alive) {
        int32_t t = dist / 22;
        int32_t lead = vmin(wave - 2, 4);
        tx += ((p.speed * isinH(p.yaw)) >> 14) * t * lead / 4;
        tz += ((p.speed * icosH(p.yaw)) >> 14) * t * lead / 4;
    }
    uint16_t aim = atan2H(tx, tz), want = aim;
    if (b.timer) { b.timer--; want = b.aux; }
    else if (dist < ki.pref) want = (uint16_t)(aim + (b.mode ? 13000 : -13000));
    int16_t err = (int16_t)(want - b.yaw);
    b.yaw = (uint16_t)(b.yaw + vmax(-ki.turn, vmin(ki.turn, err)));
    int16_t target = ki.speed;
    if (!b.timer && dist < ki.minr) target = (int16_t)(-ki.speed / 2);
    if (!b.timer && iabs(err) > 12000) target = (int16_t)(ki.speed / 3);
    if (b.speed < target) b.speed = (int16_t)vmin(b.speed + 4, target);
    else if (b.speed > target) b.speed = (int16_t)vmax(b.speed - 4, target);
    if (!moveTank(i)) {
        b.speed = 0; b.timer = 24;
        b.aux = (uint16_t)(b.yaw + ((rnd() & 1) ? 16384 : -16384));
    }
    // Look ahead for obstacles every few frames.
    if (!b.timer && ((frame + i) & 7) == 0 && b.speed > 0) {
        wpos ax = (wpos)(b.x + ((80 * SUB * isinH(b.yaw)) >> 14));
        wpos az = (wpos)(b.z + ((80 * SUB * icosH(b.yaw)) >> 14));
        if (blocked(ax, az, 0, ki.radius + 6, i)) {
            b.timer = 18;
            b.aux = (uint16_t)(b.yaw + (b.mode ? 14000 : -14000));
        }
    }
    if (!b.timer && rnd() % 200 == 0) { b.timer = 28; b.mode ^= 1; b.aux = (uint16_t)(b.yaw + (b.mode ? 16384 : -16384)); }
    if (b.cool) b.cool--;
    int16_t aimErr = (int16_t)(aim - b.yaw);
    int32_t tol = ki.tol + vmin(wave * 120, 900);
    if (!b.cool && p.alive && dist < 1100 && iabs(aimErr) < tol) {
        // Early waves aim loosely: the shell leaves a little off the true heading.
        uint16_t keep = b.yaw;
        int32_t spread = vmax(1500 - wave * 150, 250);
        b.yaw = (uint16_t)(b.yaw + rndRange(-spread, spread + 1));
        fireShot(b, 0, i);
        b.yaw = keep;
        audio::sfx(SFX_EFIRE);
        b.cool = (uint8_t)(vmax(ki.fire - wave * 4, 34) + rndRange(0, 30));
    }
}

static void updatePicks() {
    Tank &p = tk[0];
    if (pickT) pickT--;
    else {
        pickT = (uint16_t)rndRange(420, 700);
        for (uint8_t i = 0; i < MAXP; i++) {
            if (picks[i].life) continue;
            for (uint8_t tries = 0; tries < 10; tries++) {
                uint16_t a = (uint16_t)rnd();
                int32_t d = rndRange(300, 700) * SUB;
                picks[i].x = (wpos)(p.x + ((d * isinH(a)) >> 14));
                picks[i].z = (wpos)(p.z + ((d * icosH(a)) >> 14));
                if (!blocked(picks[i].x, picks[i].z, 0, 20, 255)) break;
            }
            uint8_t t = (uint8_t)(rnd() % 4);
            if (t == P_REPAIR && p.hp >= hpMax()) t = P_RAPID;
            picks[i].type = t;
            picks[i].life = 900;
            break;
        }
    }
    for (uint8_t i = 0; i < MAXP; i++) {
        Pick &k = picks[i];
        if (!k.life) continue;
        k.life--;
        if (p.y > 50 * SUB) continue;
        int32_t dx = wd(p.x, k.x) >> 4, dz = wd(p.z, k.z) >> 4;
        if (dx * dx + dz * dz > 32 * 32) continue;
        k.life = 0;
        audio::sfx(SFX_PICK);
        say(PICK_NAME[k.type], C_GREEN, 50);
        switch (k.type) {
            case P_REPAIR: if (p.hp < hpMax()) p.hp++; break;
            case P_RAPID: rapidT = 300; break;
            case P_SHIELD: shieldT = 450; shieldHits = 2; break;
            case P_OVER: overT = 300; fuel = fuelMax; break;
        }
        sparks(k.x, k.z, 16 * SUB, C_GREEN, 5);
    }
}

static uint8_t myShot;
static void vsSendShot();
#ifdef VZ_HOST
bool vzAuto;
// A test pilot for the PC harness: hunts the nearest bot, dodges with the jets.
static void autopilot() {
    Tank &p = tk[0];
    uint8_t b = 0;
    int32_t best = 0x7FFFFFFF; uint8_t bi = 0;
    for (uint8_t i = 1; i < MAXT; i++) {
        if (!tk[i].alive) continue;
        int32_t d = idist(wd(tk[i].x, p.x), wd(tk[i].z, p.z));
        if (tk[i].kind == K_UFO) d += 400 * SUB;
        if (d < best) { best = d; bi = i; }
    }
    if (bi) {
        uint16_t want = atan2H(wd(tk[bi].x, p.x), wd(tk[bi].z, p.z));
        int16_t err = (int16_t)(want - p.yaw);
        if (err > 500) b |= RIGHT_BUTTON; else if (err < -500) b |= LEFT_BUTTON;
        if (best > 380 * SUB && iabs(err) < 6000) b |= UP_BUTTON;
        if (iabs(err) < 900 && best < 1100 * SUB) b |= A_BUTTON;
        if (tk[bi].kind == K_UFO && iabs(err) < 3000) b |= B_BUTTON;
    }
    for (uint8_t i = 0; i < MAXS; i++) {
        if (!shots[i].life || !shots[i].owner) continue;
        if (idist(wd(shots[i].x, p.x), wd(shots[i].z, p.z)) < 160 * SUB && fuel > 20) b |= B_BUTTON;
    }
    chgame.cur = b;
}
#endif
static void playerUpdate(bool control) {
#ifdef VZ_HOST
    if (vzAuto && control) autopilot();
#endif
    Tank &p = tk[0];
    bool air = p.y > groundAt(p.x, p.z);
    uint8_t acc = air ? 3 : 6;
    if (control && chgame.pressed(LEFT_BUTTON)) p.turnv = (int16_t)vmax(p.turnv - 60, -440);
    else if (control && chgame.pressed(RIGHT_BUTTON)) p.turnv = (int16_t)vmin(p.turnv + 60, 440);
    else if (p.turnv > 0) p.turnv = (int16_t)vmax(p.turnv - 90, 0);
    else p.turnv = (int16_t)vmin(p.turnv + 90, 0);
    p.yaw = (uint16_t)(p.yaw + p.turnv);
    if (control && chgame.pressed(UP_BUTTON)) p.speed = (int16_t)vmin(p.speed + acc, topSpeed());
    else if (control && chgame.pressed(DOWN_BUTTON)) p.speed = (int16_t)vmax(p.speed - acc, -36);
    else if (!air) {
        if (p.speed > 0) p.speed = (int16_t)vmax(p.speed - 6, 0);
        else p.speed = (int16_t)vmin(p.speed + 6, 0);
    }
    if (!moveTank(0)) {
        if (iabs(p.speed) > 30) { audio::sfx(SFX_BUMP); shake(4, 1); }
        p.speed = (int16_t)(-p.speed / 4);
    }
    // Jump jets.
    int16_t floor = groundAt(p.x, p.z);
    bool thrust = control && chgame.pressed(B_BUTTON) && (fuel > 0 || overT);
    if (thrust) {
        p.vy = (int16_t)vmin(p.vy + 13, 60);
        if (!overT) fuel -= 2;
        if ((frame & 3) == 0) audio::sfx(SFX_JET);
        if ((frame & 1) == 0) {
            Frag &f = *newFrag();
            int32_t back = -26 * SUB;
            f.x = (wpos)(p.x + ((back * isinH(p.yaw)) >> 14)); f.z = (wpos)(p.z + ((back * icosH(p.yaw)) >> 14));
            f.y = p.y; f.vx = (int16_t)rndRange(-12, 12); f.vz = (int16_t)rndRange(-12, 12); f.vy = -30;
            f.hx = 0; f.hy = 3 * SUB; f.hz = 0; f.life = 10; f.col = C_SUNO;
        }
    }
    if (p.y > floor || p.vy > 0) {
        p.vy -= 6;
        if (p.vy < -96) p.vy = -96;
        p.y = (int16_t)(p.y + p.vy);
        if (p.y <= floor) {
            if (p.vy < -40) { audio::sfx(SFX_LAND); shake(6, 2); }
            p.y = floor; p.vy = 0;
        }
    } else {
        p.y = floor;
        if (!thrust && fuel < fuelMax) fuel++;
    }
    if (fuel < 0) fuel = 0;
    // The cannon.
    if (p.cool) p.cool--;
    if (control && chgame.pressed(A_BUTTON) && !p.cool) {
        if (upl[U_TWIN]) { fireShot(p, -7, 0); fireShot(p, 7, 0); }
        else if (vsMode) { fireShot(p, 0, 0, ++myShot); vsSendShot(); }
        else fireShot(p, 0, 0);
        audio::sfx(SFX_SHOOT);
        p.cool = reload();
        shake(3, 1);
    }
    if (rapidT) rapidT--;
    if (shieldT) shieldT--;
    if (overT) overT--;
}

// ------------------------------------------------------------ link battle
// 2-4 players over the LoRa link. Each handheld runs the battle and owns only
// its own tank: it sends STATE ~10 Hz, a SHOT when it fires, and a HIT when it
// is hit (the victim decides). Remote tanks are drawn from dead reckoning,
// eased toward each new STATE. No bots, no pickups, no shop: first to 5 kills.
struct Peer {
    uint8_t id, ready, slot, kills, seq, gotState, hitShot, hitArmor, lost;
    uint16_t nonce, seen, at;           // seen/at: frame numbers
    wpos px, pz; int16_t py, vx, vz; uint16_t pyaw;   // last STATE and its velocity per frame
};
static Peer peers[net::MAXPLAYERS - 1];
static uint8_t nPeers, myId, myKills, mySeq, killsToWin = 5, linkStage, winner;
static uint16_t myNonce, respawnT, startResendT, aloneT, nextStateF, nextHelloF;
static bool myReady, quitAsk;
static uint8_t matchIds[net::MAXPLAYERS], matchN;
static net::Hit pendingHit; static uint8_t pendingHitT;
enum { LS_RADIO, LS_NORADIO, LS_LOBBY };
static const uint8_t PCOL[net::MAXPLAYERS] = { C_CYAN, C_RED, C_SUNO, C_GREEN };
static const int16_t SPAWN[net::MAXPLAYERS][2] = { { 0, -560 }, { 0, 560 }, { -560, 0 }, { 560, 0 } };

static uint8_t placeOf(uint8_t id) {
    for (uint8_t i = 0; i < matchN; i++) if (matchIds[i] == id) return i;
    return 0;
}
static Peer *peerById(uint8_t id) {
    for (uint8_t i = 0; i < nPeers; i++) if (peers[i].id == id) return &peers[i];
    return nullptr;
}
static Peer *peerBySlot(uint8_t slot) {
    for (uint8_t i = 0; i < nPeers; i++) if (peers[i].slot == slot) return &peers[i];
    return nullptr;
}
static void dropPeer(uint8_t i) {
    if (peers[i].slot) tk[peers[i].slot].alive = 0;
    peers[i] = peers[--nPeers];
}
static void newId() {
    myId = (uint8_t)(1 + rnd() % 250);
    myNonce = (uint16_t)rnd();
}
static void sendHello() {
    net::Hello h = { myId, net::VERSION, myNonce, (uint8_t)myReady, 0 };
    lora::send(net::T_HELLO, &h, sizeof(h));
}
static void sendBye() {
    net::Bye b = { myId };
    lora::send(net::T_BYE, &b, sizeof(b));
}

// Spawn at the point farthest from everyone else.
static void vsSpawn() {
    Tank &p = tk[0];
    int32_t best = -1; uint8_t bi = placeOf(myId);
    for (uint8_t k = 0; k < net::MAXPLAYERS; k++) {
        int32_t nearest = 0x7FFFFFFF;
        for (uint8_t i = 1; i < MAXT; i++)
            if (tk[i].alive) nearest = vmin(nearest, idist(wd(tk[i].x, (wpos)(SPAWN[k][0] * SUB)), wd(tk[i].z, (wpos)(SPAWN[k][1] * SUB))));
        if (nearest != 0x7FFFFFFF && nearest > best) { best = nearest; bi = k; }
    }
    p.x = (wpos)(SPAWN[bi][0] * SUB); p.z = (wpos)(SPAWN[bi][1] * SUB);
    p.yaw = atan2H(-SPAWN[bi][0], -SPAWN[bi][1]);            // face the middle
    p.y = 0; p.vy = 0; p.speed = 0; p.turnv = 0; p.cool = 0;
    p.kind = K_PLAYER; p.alive = 1; p.hp = hpMax();
    fuel = fuelMax; crackT = 0; hurtT = 0;
}

static void beginMatch(const net::Start &st) {
    vsMode = true;
    matchN = st.n; memcpy(matchIds, st.ids, sizeof(matchIds));
    killsToWin = st.killsToWin;
    for (uint8_t i = 0; i < U_COUNT; i++) upl[i] = 0;
    for (uint8_t i = 0; i < MAXT; i++) tk[i].alive = 0;
    for (uint8_t i = 0; i < MAXS; i++) shots[i].life = 0;
    for (uint8_t i = 0; i < MAXP; i++) picks[i].life = 0;
    for (uint8_t i = 0; i < MAXF; i++) frags[i].life = 0;
    // Players not in the START list are dropped; the rest get a tank slot.
    for (uint8_t i = 0; i < nPeers;) {
        Peer &q = peers[i];
        bool in = false;
        for (uint8_t k = 0; k < matchN; k++) if (matchIds[k] == q.id) in = true;
        if (!in) { dropPeer(i); continue; }
        q.slot = (uint8_t)(i + 1); q.kills = 0; q.gotState = 0; q.hitShot = 0xFF; q.lost = 0;
        Tank &t = tk[q.slot];
        t.kind = K_TANK; t.mode = PCOL[placeOf(q.id)]; t.hp = 3; t.alive = 0;
        i++;
    }
    fuelMax = 60; rapidT = shieldT = overT = 0; shieldHits = 0;
    nextStateF = frame;
    myKills = 0; mySeq = 0; winner = 0xFF; respawnT = 0; quitAsk = false; pendingHitT = 0; aloneT = 0;
    msgT = 0; shakeT = 0;
    vsSpawn();
    state = ST_VS; stateT = 0;
    say("FIGHT!", C_SUNY, 45);
    audio::sfx(SFX_WAVE);
    NETLOG("NET start: me %d, %d players, first to %d\n", myId, matchN, killsToWin);
}

static void endMatch(uint8_t who) {          // who: 0 = me, else a tank slot, 0xFE = everyone left
    winner = who; state = ST_VSEND; stateT = 0;
    audio::sfx(who == 0 ? SFX_WAVE : SFX_BOOM);
#ifdef VZ_HOST
    Peer *wq = peerBySlot(who);
    NETLOG("NET end f%d: me %d, winner id %d, my kills %d\n", frame, myId, who == 0 ? myId : wq ? wq->id : who, myKills);
#endif
}

static void vsHurt(uint8_t owner, uint8_t shotId) {
    Tank &p = tk[0];
    if (!p.alive) return;
    p.hp--;
    audio::sfx(SFX_HURT);
    pal::flash(C_HAZE, 0xF31, 8);
    shake(12, 4);
    crackT = 20; crackSeed = rnd(); hurtT = 12;
    Peer *q = peerBySlot(owner);
    pendingHit = { myId, q ? q->id : (uint8_t)0, shotId, (uint8_t)(p.hp > 0 ? p.hp : 0) };
    lora::send(net::T_HIT, &pendingHit, sizeof(pendingHit));
    pendingHitT = 8;                                  // and once more in 8 frames
    if (p.hp <= 0) {
        p.alive = 0; respawnT = 90; crackT = 60;
        shake(25, 5); audio::sfx(SFX_BOOM);
        say("DESTROYED", C_RED, 60);
    }
}

static void vsSendShot() {
    const Tank &p = tk[0];
    net::Shot m = { myId, myShot, p.x, p.z, p.y, p.yaw };
    lora::send(net::T_SHOT, &m, sizeof(m));
}

static void netReceive() {
    lora::Frame f;
    while (lora::recv(f)) {
        switch (f.type) {
        case net::T_HELLO: {
            if (f.len < sizeof(net::Hello)) break;
            net::Hello h; memcpy(&h, f.data, sizeof(h));
            if (h.version != net::VERSION) break;
            if (h.id == myId) { if (h.nonce != myNonce) { newId(); sendHello(); } break; }   // same id, someone else: re-roll
            Peer *q = peerById(h.id);
            if (!q && nPeers < net::MAXPLAYERS - 1) {
                q = &peers[nPeers++]; memset(q, 0, sizeof(*q));
                q->id = h.id; audio::sfx(SFX_JOIN);
            }
            if (q) { q->nonce = h.nonce; q->ready = h.ready; q->seen = frame; }
            break;
        }
        case net::T_START: {
            if (f.len < sizeof(net::Start) || state != ST_LINK || linkStage != LS_LOBBY) break;
            net::Start st; memcpy(&st, f.data, sizeof(st));
            for (uint8_t i = 0; i < st.n && i < net::MAXPLAYERS; i++) if (st.ids[i] == myId) { beginMatch(st); break; }
            break;
        }
        case net::T_STATE: {
            if (f.len < sizeof(net::State) || !vsMode) break;
            net::State m; memcpy(&m, f.data, sizeof(m));
            Peer *q = peerById(m.id);
            if (!q || !q->slot) break;
            // Old news, but only judged against a recent packet: seq is 8 bits at
            // 10 Hz, so after a 13-25 s silence a newer seq looks older and every
            // packet would be thrown away until it wrapped round again.
            if (q->gotState && (uint16_t)(frame - q->seen) < 30 && (int8_t)(m.seq - q->seq) <= 0) break;
            if (q->lost) { q->lost = 0; say("LINK BACK", C_GREEN, 30); NETLOG("NET back f%d: me %d hears %d\n", frame, myId, m.id); }
            Tank &t = tk[q->slot];
            uint16_t dt = q->gotState ? (uint16_t)(frame - q->at) : 0;
            if (dt && dt < 30) {
                q->vx = (int16_t)(wd(m.x, q->px) / (int16_t)dt);
                q->vz = (int16_t)(wd(m.z, q->pz) / (int16_t)dt);
            } else q->vx = q->vz = 0;
            bool wasAlive = t.alive, nowAlive = !(m.flags & net::F_DEAD);
            if (nowAlive && !wasAlive) { t.x = m.x; t.z = m.z; t.yaw = m.yaw; q->vx = q->vz = 0; }   // (re)spawned: snap
            if (!nowAlive && wasAlive) {
                shatter(M_TANK, t.x, t.z, t.y, t.yaw, 8, t.mode);
                sparks(t.x, t.z, (int16_t)(t.y + 10 * SUB), C_SUNY, 6);
                audio::sfx(SFX_BOOM);
            }
            t.alive = nowAlive; t.hp = (int8_t)m.armor; t.y = m.y;
            q->px = m.x; q->pz = m.z; q->py = m.y; q->pyaw = m.yaw;
            q->seq = m.seq; q->at = frame; q->seen = frame; q->gotState = 1;
            q->kills = m.kills;
            break;
        }
        case net::T_SHOT: {
            if (f.len < sizeof(net::Shot) || !vsMode) break;
            net::Shot m; memcpy(&m, f.data, sizeof(m));
            Peer *q = peerById(m.id);
            if (!q || !q->slot) break;
            Tank t = tk[q->slot];
            t.x = m.x; t.z = m.z; t.y = m.y; t.yaw = m.yaw;
            fireShot(t, 0, q->slot, m.shot);
            audio::sfx(SFX_EFIRE);
            break;
        }
        case net::T_HIT: {
            if (f.len < sizeof(net::Hit) || !vsMode) break;
            net::Hit h; memcpy(&h, f.data, sizeof(h));
            if (h.shooter != myId) break;
            Peer *q = peerById(h.victim);
            if (!q || (q->hitShot == h.shot && q->hitArmor == h.armorLeft)) break;   // the repeat
            q->hitShot = h.shot; q->hitArmor = h.armorLeft;
            if (h.armorLeft == 0) {
                myKills++;
                say("KILL!", C_SUNY, 45);
                score += 100;
                NETLOG("NET kill f%d: me %d got %d (%d kills)\n", frame, myId, h.victim, myKills);
            } else { say("HIT!", C_SUNY, 25); audio::sfx(SFX_PING); }
            break;
        }
        case net::T_BYE: {
            if (f.len < 1) break;
            for (uint8_t i = 0; i < nPeers; i++)
                if (peers[i].id == f.data[0]) { say("PLAYER LEFT", C_RED, 60); dropPeer(i); break; }
            break;
        }
        }
    }
}

// The lobby: find the radio, see who's around, ready up.
static void linkUpdate() {
    if (linkStage == LS_RADIO) {
        if (stateT == 3) {                       // a frame of "STARTING RADIO" first: begin() blocks ~1.5 s
            lora::Status s = lora::begin();
            if (s == lora::READY) {
                linkStage = LS_LOBBY; nPeers = 0; myReady = false;
                rngState ^= lora::entropy();
                if (!rngState) rngState = 0x2545F491u;
                newId();
            } else linkStage = LS_NORADIO;
        }
        return;
    }
    if (linkStage == LS_NORADIO) {
        if (chgame.justPressed(A_BUTTON)) { linkStage = LS_RADIO; stateT = 0; }
        if (chgame.justPressed(B_BUTTON)) { state = ST_TITLE; stateT = 0; }
        return;
    }
    if (chgame.justPressed(A_BUTTON)) { myReady = !myReady; sendHello(); audio::sfx(SFX_MOVE); }
    if (chgame.justPressed(B_BUTTON)) { sendBye(); state = ST_TITLE; stateT = 0; return; }
    if ((int16_t)(frame - nextHelloF) >= 0) {                // ~2 Hz, random gap for the same reason as STATE
        nextHelloF = (uint16_t)(frame + 12 + rnd() % 7);
        sendHello();
    }
    for (uint8_t i = 0; i < nPeers;)                         // forget anyone silent for 3 s
        if ((uint16_t)(frame - peers[i].seen) > 90) dropPeer(i); else i++;
    // The lowest id starts the match once everyone (2+) is ready.
    if (!myReady || !nPeers) return;
    for (uint8_t i = 0; i < nPeers; i++) if (!peers[i].ready || peers[i].id < myId) return;
    net::Start st = { myId, 5, (uint8_t)(nPeers + 1), { 0, 0, 0, 0 } };
    st.ids[0] = myId;
    for (uint8_t i = 0; i < nPeers; i++) st.ids[i + 1] = peers[i].id;
    for (uint8_t i = 1; i < st.n; i++)                       // sort ascending
        for (uint8_t j = i; j > 0 && st.ids[j] < st.ids[j - 1]; j--) { uint8_t t = st.ids[j]; st.ids[j] = st.ids[j - 1]; st.ids[j - 1] = t; }
    lora::send(net::T_START, &st, sizeof(st));
    beginMatch(st);
    startResendT = 60;                                       // keep repeating it for 2 s
}

// My tank, ~10 times a second: every 2, 3 or 4 frames at random.
//
// Why random: the radios don't listen before talking, and a module can't hear
// while it transmits. The old fixed every-3rd-frame slot kept two handhelds'
// packets at the same offset from each other, and their clocks drift apart
// only slowly, so once their send times lined up they talked over each other
// for many seconds in a row ("LINK LOST", sometimes for minutes). A random
// gap makes each collision a one-off instead (~1 packet in 10 at 2 players).
static void sendState() {
    if ((int16_t)(frame - nextStateF) < 0) return;
    nextStateF = (uint16_t)(frame + 2 + rnd() % 3);
    const Tank &p = tk[0];
    net::State m = { myId, ++mySeq, p.x, p.z, p.y, p.yaw,
                     (uint8_t)((p.alive ? 0 : net::F_DEAD) | (p.y > 0 ? net::F_JUMP : 0)),
                     (uint8_t)(p.hp > 0 ? p.hp : 0), myKills };
    lora::send(net::T_STATE, &m, sizeof(m));
}

// Who has reached the target: 0 = me, a tank slot, 0xFD = more than one (a draw), 0xFF = nobody yet.
static uint8_t whoWon() {
    uint8_t w = myKills >= killsToWin ? 0 : 0xFF;
    for (uint8_t i = 0; i < nPeers; i++)
        if (peers[i].kills >= killsToWin) w = w == 0xFF ? peers[i].slot : 0xFD;
    return w;
}

static void vsUpdate() {
    Tank &p = tk[0];
    if (startResendT) {                                      // host: in case a START got lost
        if (startResendT-- % 12 == 0) {
            net::Start st = { myId, killsToWin, matchN, { 0, 0, 0, 0 } };
            memcpy(st.ids, matchIds, sizeof(st.ids));
            lora::send(net::T_START, &st, sizeof(st));
        }
    }
    if (quitAsk) {
        if (chgame.justPressed(START_BUTTON)) { sendBye(); vsMode = false; state = ST_TITLE; stateT = 0; return; }
        if (chgame.justPressed(A_BUTTON)) quitAsk = false;
    } else if (chgame.justPressed(START_BUTTON)) quitAsk = true;
    if (p.alive) playerUpdate(true);
    else if (respawnT && !--respawnT) vsSpawn();
    if (pendingHitT && !--pendingHitT) lora::send(net::T_HIT, &pendingHit, sizeof(pendingHit));
    // Remote tanks: run on from the last STATE, and ease the drawn tank toward that.
    for (uint8_t i = 0; i < nPeers; i++) {
        Peer &q = peers[i];
        Tank &t = tk[q.slot];
        uint16_t age = (uint16_t)(frame - q.at);
        if (q.gotState && (uint16_t)(frame - q.seen) > 60) {        // 2 s of silence
            if (t.alive) say("LINK LOST", C_RED, 45);
            if (!q.lost) NETLOG("NET lost f%d: me %d lost %d\n", frame, myId, q.id);
            t.alive = 0; q.lost = 1;
            continue;
        }
        if (!t.alive) continue;
        uint16_t a = age > 15 ? 15 : age;
        wpos tx = (wpos)(q.px + q.vx * a), tz = (wpos)(q.pz + q.vz * a);
        t.x = (wpos)(t.x + wd(tx, t.x) / 3);
        t.z = (wpos)(t.z + wd(tz, t.z) / 3);
        t.yaw = (uint16_t)(t.yaw + (int16_t)(q.pyaw - t.yaw) / 3);
        t.speed = (int16_t)idist(q.vx, q.vz);
    }
    updateShots();
    sendState();
    if (!nPeers) { if (++aloneT > 60) endMatch(0xFE); return; } else aloneT = 0;
    uint8_t w = whoWon();
    if (w != 0xFF) endMatch(w);
}

static void vsEndUpdate() {
    if (stateT < 60) {                       // keep telling the others the final score,
        sendState();                         // and hear theirs: two can finish at once
        if (winner != 0xFE) { uint8_t w = whoWon(); if (w != 0xFF && w != winner) { winner = w; NETLOG("NET result now %d\n", w); } }
    }
    if (stateT < 45) return;
    if (chgame.justPressed(A_BUTTON)) {                      // back to the lobby, radio still up
        vsMode = false; state = ST_LINK; stateT = 0; linkStage = LS_LOBBY; myReady = false;
        for (uint8_t i = 0; i < nPeers; i++) { peers[i].ready = 0; peers[i].slot = 0; peers[i].seen = frame; }
    }
    if (chgame.justPressed(B_BUTTON)) { sendBye(); vsMode = false; state = ST_TITLE; stateT = 0; }
}

// -------------------------------------------------------------- game flow
static void newGame() {
    for (uint8_t i = 0; i < U_COUNT; i++) upl[i] = 0;
    for (uint8_t i = 0; i < MAXT; i++) tk[i].alive = 0;
    for (uint8_t i = 0; i < MAXS; i++) shots[i].life = 0;
    for (uint8_t i = 0; i < MAXP; i++) picks[i].life = 0;
    for (uint8_t i = 0; i < MAXF; i++) frags[i].life = 0;
    Tank &p = tk[0];
    p.x = 0; p.z = 0; p.yaw = 0; p.y = 0; p.vy = 0; p.speed = 0; p.turnv = 0;
    p.kind = K_PLAYER; p.alive = 1; p.hp = hpMax(); p.cool = 0;
    fuelMax = 60; fuel = fuelMax;
    rapidT = shieldT = overT = 0; shieldHits = 0;
    pickT = 300; msgT = 0; crackT = 0; hurtT = 0; shakeT = 0;
    score = 0; credits = 0; wave = 0; newHi = false;
    rngState ^= frame * 2654435761u;
    startWave();
    state = ST_PLAY; stateT = 0;
}

static void updatePlay() {
    playerUpdate(true);
    for (uint8_t i = 1; i < MAXT; i++) if (tk[i].alive) botUpdate(i);
    updateShots();
    updatePicks();
    if (bannerT) bannerT--;
    if (spawnT) spawnT--;
    else if (toSpawn && botsAlive(false) < waveConcurrent(wave)) {
        uint8_t heavyPct = (uint8_t)vmin(wave > 2 ? (wave - 2) * 12 : 0, 50);
        if (spawnBot((uint8_t)(rnd() % 100) < heavyPct ? K_HEAVY : K_TANK)) toSpawn--;
        spawnT = 40;
    }
    if (wave >= 2 && (frame % 600) == 300 && rnd() % 3 == 0) {
        bool ufo = false;
        for (uint8_t i = 1; i < MAXT; i++) if (tk[i].alive && tk[i].kind == K_UFO) ufo = true;
        if (!ufo) spawnBot(K_UFO);
    }
    if (!toSpawn && !botsAlive(false) && state == ST_PLAY) {
        state = ST_CLEAR; stateT = 0;
        uint32_t bonus = 200 + 50 * (uint32_t)wave;
        score += bonus; credits += bonus;
        audio::sfx(SFX_WAVE);
    }
    // Radar ping while something is close.
    if ((frame % 40) == 0) {
        for (uint8_t i = 1; i < MAXT; i++) {
            if (!tk[i].alive || tk[i].kind == K_UFO) continue;
            if ((idist(wd(tk[i].x, tk[0].x), wd(tk[i].z, tk[0].z)) >> 4) < 900) { audio::sfx(SFX_PING); break; }
        }
    }
}

static void updateShop() {
#ifdef VZ_HOST
    if (vzAuto) {
        static const uint8_t ORDER[] = { U_CANNON, U_ARMOR, U_JETS, U_TWIN, U_CANNON, U_TREADS, U_ARMOR, U_CANNON };
        if (stateT % 10 == 5) {
            for (uint8_t k = 0; k < sizeof(ORDER); k++) {
                uint8_t u = ORDER[k];
                if (upl[u] < UP_MAX[u] && credits >= UP_COST[u][upl[u]]) { shopSel = u; chgame.cur = A_BUTTON; chgame.prev = 0; break; }
            }
            if (tk[0].hp < hpMax() && credits >= UP_COST[U_REPAIR][0] && chgame.cur == 0) { shopSel = U_REPAIR; chgame.cur = A_BUTTON; chgame.prev = 0; }
        } else if (stateT > 60) { chgame.cur = START_BUTTON; chgame.prev = 0; }
        else chgame.cur = 0;
    }
#endif
    if (chgame.repeat(UP_BUTTON)) { shopSel = (uint8_t)((shopSel + U_COUNT - 1) % U_COUNT); audio::sfx(SFX_MOVE); }
    if (chgame.repeat(DOWN_BUTTON)) { shopSel = (uint8_t)((shopSel + 1) % U_COUNT); audio::sfx(SFX_MOVE); }
    if (chgame.justPressed(A_BUTTON)) {
        uint8_t s = shopSel;
        bool can;
        uint16_t cost;
        if (s == U_REPAIR) { cost = UP_COST[s][0]; can = tk[0].hp < hpMax(); }
        else { can = upl[s] < UP_MAX[s]; cost = can ? UP_COST[s][upl[s]] : 0; }
        if (can && credits >= cost) {
            credits -= cost;
            if (s == U_REPAIR) tk[0].hp = hpMax();
            else {
                upl[s]++;
                if (s == U_ARMOR) tk[0].hp++;
                if (s == U_JETS) { fuelMax = (int16_t)(60 + 30 * upl[U_JETS]); fuel = fuelMax; }
            }
            audio::sfx(SFX_BUY);
        } else audio::sfx(SFX_NOPE);
    }
    if (chgame.justPressed(START_BUTTON) || chgame.justPressed(B_BUTTON)) {
        state = ST_PLAY; stateT = 0;
        startWave();
    }
}

static void endGame() {
    state = ST_OVER; stateT = 0;
    if (score > saved.hi || wave > saved.bestWave) {
        newHi = score > saved.hi;
        if (score > saved.hi) saved.hi = score;
        if (wave > saved.bestWave) saved.bestWave = wave;
        saveDirty = true;
    }
}

static void update() {
    frame++;
    stateT++;
    if (shakeT) { shakeT--; shakeX = (int8_t)rndRange(-shakeA, shakeA + 1); shakeY = (int8_t)rndRange(-shakeA, shakeA + 1); }
    else shakeX = shakeY = 0;
    if (msgT) msgT--;
    if (crackT && crackT != 255) crackT--;
    if (hurtT) hurtT--;
    updateFrags();
    if (lora::status() == lora::READY) netReceive();
    switch (state) {
        case ST_TITLE:
            if (chgame.justPressed(UP_BUTTON) || chgame.justPressed(DOWN_BUTTON)) { menuSel ^= 1; audio::sfx(SFX_MOVE); }
            if (chgame.justPressed(A_BUTTON) || chgame.justPressed(START_BUTTON)) {
                audio::sfx(SFX_BUY);
                if (menuSel == 0) newGame();
                else {
                    state = ST_LINK; stateT = 0; nPeers = 0; myReady = false;
                    linkStage = lora::status() == lora::READY ? LS_LOBBY : LS_RADIO;
                }
            }
            break;
        case ST_LINK:
            linkUpdate();
            break;
        case ST_VS:
            vsUpdate();
            break;
        case ST_VSEND:
            vsEndUpdate();
            break;
        case ST_PLAY:
            if (chgame.justPressed(START_BUTTON)) { state = ST_PAUSE; audio::sfx(SFX_MOVE); break; }
            updatePlay();
            break;
        case ST_PAUSE:
            if (chgame.justPressed(START_BUTTON) || chgame.justPressed(A_BUTTON)) { state = ST_PLAY; audio::sfx(SFX_MOVE); }
            break;
        case ST_CLEAR:
            playerUpdate(false);
            updateShots();
            if (stateT > 75) { state = ST_SHOP; stateT = 0; shopSel = 0; }
            break;
        case ST_SHOP:
            updateShop();
            break;
        case ST_DEAD:
            for (uint8_t i = 1; i < MAXT; i++) if (tk[i].alive) botUpdate(i);
            updateShots();
            if (stateT > 80) endGame();
            break;
        case ST_OVER:
            if (stateT > 30 && (chgame.justPressed(A_BUTTON) || chgame.justPressed(START_BUTTON))) {
                state = ST_TITLE; stateT = 0; crackT = 0;
            }
            break;
    }
}

// ------------------------------------------------------------------ drawing
static void utoa10(char *buf, uint32_t v) {
    char t[11]; uint8_t n = 0;
    do { t[n++] = (char)('0' + v % 10); v /= 10; } while (v);
    for (uint8_t i = 0; i < n; i++) buf[i] = t[n - 1 - i];
    buf[n] = 0;
}
static void textC(int y, const char *s, uint8_t c) { text35(64 - text35Width(s) / 2, y, s, c); }
static void textC2(int y, const char *s, uint8_t c) { text35x2(64 - text35Width(s), y, s, c); }

static void drawWorld() {
    for (uint8_t i = 0; i < NOBS; i++) {
        const ObstInfo &oi = OBST[obs[i].type];
        drawModel(*oi.m, obs[i].x, obs[i].z, 0, (uint16_t)(obs[i].yaw << 8), 8, oi.col);
    }
    for (uint8_t i = 1; i < MAXT; i++) {
        const Tank &b = tk[i];
        if (!b.alive) continue;
        const KindInfo &ki = KINDS[b.kind];
        drawModel(b.kind == K_UFO ? M_UFO : M_TANK, b.x, b.z, b.y, b.yaw, ki.scale8, vsMode ? b.mode : ki.col);
    }
    for (uint8_t i = 0; i < MAXP; i++) {
        const Pick &k = picks[i];
        if (!k.life || (k.life < 120 && (frame & 4))) continue;
        int32_t bob = 18 * SUB + ((isinH((uint16_t)(frame * 1400)) * 4 * SUB) >> 14);
        drawModel(M_OCTA, k.x, k.z, bob, (uint16_t)(frame * 900), 8, C_GREEN);
    }
    CV a, b;
    for (uint8_t i = 0; i < MAXS; i++) {
        const Shot &s = shots[i];
        if (!s.life) continue;
        int32_t dx = wd(s.x, camX), dz = wd(s.z, camZ), y = s.y - camEye;
        toCam(dx, y, dz, a);
        toCam(dx - s.vx * 2 / 3, y, dz - s.vz * 2 / 3, b);
        seg3(a, b, s.owner ? C_RED : C_SUNY);
        toCam(dx, y + 3 * SUB, dz, a); toCam(dx, y - 3 * SUB, dz, b);
        seg3(a, b, C_WHITE);
    }
    for (uint8_t i = 0; i < MAXF; i++) {
        const Frag &f = frags[i];
        if (!f.life) continue;
        int32_t dx = wd(f.x, camX), dz = wd(f.z, camZ), y = f.y - camEye;
        toCam(dx - f.hx, y - f.hy, dz - f.hz, a);
        toCam(dx + f.hx, y + f.hy, dz + f.hz, b);
        seg3(a, b, f.life < 8 ? C_PINKD : f.col);
    }
}

static void drawRadar() {
    const int cx = 64, cy = 13, r = 12;
    const int32_t RANGE = 1600 * SUB;
    gfx_fillCircle(cx, cy, r, C_K);
    gfx_circle(cx, cy, r, C_CYAND);
    gfx_line(cx, cy, cx - 6, cy - 7, C_CYAND);
    gfx_line(cx, cy, cx + 6, cy - 7, C_CYAND);
    uint16_t sw = (uint16_t)(frame * 2200);
    gfx_line(cx, cy, cx + ((isinH(sw) * (r - 1)) >> 14), cy - ((icosH(sw) * (r - 1)) >> 14), C_CYAN);
    CV c;
    for (uint8_t i = 1; i < MAXT; i++) {
        if (!tk[i].alive) continue;
        toCam(wd(tk[i].x, camX), 0, wd(tk[i].z, camZ), c);
        if (idist(c.x, c.z) >= RANGE) continue;
        int px = cx + (int)(c.x * r / RANGE), py = cy - (int)(c.z * r / RANGE);
        uint8_t col = vsMode ? tk[i].mode : tk[i].kind == K_UFO ? C_WHITE : tk[i].kind == K_HEAVY ? C_SUNO : C_RED;
        gfx_fillRect(px, py, 2, 2, col);
    }
    for (uint8_t i = 0; i < MAXP; i++) {
        if (!picks[i].life) continue;
        toCam(wd(picks[i].x, camX), 0, wd(picks[i].z, camZ), c);
        if (idist(c.x, c.z) >= RANGE) continue;
        gfx_pixel(cx + (int)(c.x * r / RANGE), cy - (int)(c.z * r / RANGE), C_GREEN);
    }
    gfx_pixel(cx, cy, C_WHITE);
}

static void drawCracks() {
    uint32_t s = crackSeed;
    uint8_t n = crackT == 255 ? 9 : 5;
    int cx = 30 + (int)(s % 68), cy = 30 + (int)((s >> 8) % 60);
    for (uint8_t i = 0; i < n; i++) {
        s = s * 1103515245u + 12345u;
        uint16_t a = (uint16_t)(i * (65536 / n) + (s >> 20));
        int len = 30 + (int)((s >> 9) % 70);
        int x0 = cx, y0 = cy;
        for (uint8_t seg = 0; seg < 3; seg++) {
            s = s * 1103515245u + 12345u;
            a = (uint16_t)(a + (int16_t)((s >> 16) % 6000) - 3000);
            int x1 = x0 + (int)((isinH(a) * (len / 3)) >> 14), y1 = y0 - (int)((icosH(a) * (len / 3)) >> 14);
            line2(x0, y0, x1, y1, C_WHITE);
            x0 = x1; y0 = y1;
        }
    }
}

static void drawHud() {
    const Tank &p = tk[0];
    char buf[12];
    if (vsMode) {                                   // kills: mine top left, theirs top right
        buf[0] = 'K'; utoa10(buf + 1, myKills);
        text35(2, 2, buf, C_CYAN);
        int x = 126;
        for (uint8_t i = 0; i < nPeers; i++) {
            utoa10(buf, peers[i].kills);
            x -= text35Width(buf);
            text35(x, 2, buf, tk[peers[i].slot].mode);
            x -= 4;
        }
        buf[0] = 'T'; buf[1] = 'O'; buf[2] = ' '; utoa10(buf + 3, killsToWin);
        text35(2, 9, buf, C_CYAND);
    } else {
        utoa10(buf, score);
        text35(2, 2, buf, C_CYAN);
        buf[0] = 'W'; utoa10(buf + 1, wave);
        text35(126 - text35Width(buf), 2, buf, C_CYAN);
    }
    drawRadar();
    // Gun sight: red when a tank sits in it.
    uint8_t sc = C_CYAN;
    CV c;
    for (uint8_t i = 1; i < MAXT; i++) {
        if (!tk[i].alive) continue;
        toCam(wd(tk[i].x, camX), 0, wd(tk[i].z, camZ), c);
        if (c.z > 0 && c.z < 1200 * SUB && iabs(c.x) < c.z / 14 + KINDS[tk[i].kind].radius * SUB / 2) {
            if (tk[i].kind != K_UFO || iabs(tk[i].y - p.y - 10 * SUB) < 16 * SUB) sc = C_RED;
        }
    }
    gfx_hline(54, HZ - 9, 21, sc); gfx_hline(54, HZ + 9, 21, sc);
    gfx_vline(54, HZ - 9, 4, sc); gfx_vline(74, HZ - 9, 4, sc);
    gfx_vline(54, HZ + 6, 4, sc); gfx_vline(74, HZ + 6, 4, sc);
    gfx_vline(64, HZ - 15, 6, sc); gfx_vline(64, HZ + 10, 6, sc);
    // Which way the nearest enemy is, when it is off screen.
    int32_t best = 0x7FFFFFFF; int8_t side = 0;
    for (uint8_t i = 1; i < MAXT; i++) {
        if (!tk[i].alive || tk[i].kind == K_UFO) continue;
        toCam(wd(tk[i].x, camX), 0, wd(tk[i].z, camZ), c);
        int32_t d = idist(c.x, c.z);
        if (d >= best) continue;
        best = d;
        if (c.z > 0 && iabs(c.x) < c.z) side = 0;
        else if (c.z < 0 && iabs(c.x) < -c.z) side = 3;
        else side = c.x < 0 ? 1 : 2;
    }
    if (msgT) textC(HZ + 20, msg, msgCol);
    else if (side && best < 1300 * SUB && (frame & 8)) {
        static const char *const SIDE[4] = { "", "< ENEMY LEFT", "ENEMY RIGHT >", "ENEMY TO REAR" };
        textC(HZ + 20, SIDE[side], C_RED);
    }
    // Bottom row: armour, jet fuel, the gun.
    int8_t m = hpMax();
    for (int8_t i = 0; i < m; i++) {
        int x = 3 + i * 6;
        if (i < p.hp) gfx_fillRect(x, 121, 5, 5, hurtT && (frame & 2) ? C_WHITE : C_RED);
        else gfx_rect(x, 121, 5, 5, C_PINKD);
    }
    if (shieldT) gfx_rect(1, 119, m * 6 + 3, 9, (frame & 4) ? C_CYAN : C_CYAND);
    text35(44, 122, "JET", overT ? C_SUNY : C_CYAND);
    gfx_rect(57, 121, 24, 5, C_CYAND);
    int fw = overT ? 22 : (int)(fuel * 22 / (fuelMax ? fuelMax : 1));
    if (fw > 0) gfx_fillRect(58, 122, fw, 3, overT ? C_SUNY : C_CYAN);
    text35(87, 122, "GUN", rapidT ? C_SUNY : C_CYAND);
    gfx_rect(100, 121, 25, 5, C_CYAND);
    int gw = p.cool ? 23 - (int)(p.cool * 23 / reload()) : 23;
    if (gw > 0) gfx_fillRect(101, 122, gw, 3, rapidT ? C_SUNY : C_PINK);
    if (bannerT && (bannerT > 20 || (frame & 2))) {
        buf[0] = 'W'; buf[1] = 'A'; buf[2] = 'V'; buf[3] = 'E'; buf[4] = ' '; utoa10(buf + 5, wave);
        gfx_fillRect(28, 28, 72, 16, C_K);
        textC2(31, buf, C_SUNY);
    }
}

// Title lettering: line strokes on a 4x6 grid, slanted.
static const uint8_t G_V[] = { 0,0,2,6, 2,6,4,0 };
static const uint8_t G_E[] = { 4,0,0,0, 0,0,0,6, 0,6,4,6, 0,3,3,3 };
static const uint8_t G_C[] = { 4,0,0,0, 0,0,0,6, 0,6,4,6 };
static const uint8_t G_T[] = { 0,0,4,0, 2,0,2,6 };
static const uint8_t G_O[] = { 0,0,4,0, 4,0,4,6, 4,6,0,6, 0,6,0,0 };
static const uint8_t G_R[] = { 0,6,0,0, 0,0,4,0, 4,0,4,3, 4,3,0,3, 1,3,4,6 };
static const uint8_t G_Z[] = { 0,0,4,0, 4,0,0,6, 0,6,4,6 };
static const uint8_t G_N[] = { 0,6,0,0, 0,0,4,6, 4,6,4,0 };
static void glyphLines(const uint8_t *g, uint8_t n, int x, int y, int s, uint8_t col) {
    for (uint8_t i = 0; i < n; i += 4) {
        int x0 = x + g[i] * s + (6 - g[i + 1]) * s / 3, y0 = y + g[i + 1] * s;
        int x1 = x + g[i + 2] * s + (6 - g[i + 3]) * s / 3, y1 = y + g[i + 3] * s;
        gfx_line(x0, y0, x1, y1, col);
        gfx_line(x0 + 1, y0, x1 + 1, y1, col);
    }
}
static void drawWord(const char *w, int x, int y, int s, uint8_t col) {
    for (; *w; w++, x += 5 * s + 2) {
        switch (*w) {
            case 'V': glyphLines(G_V, sizeof(G_V), x, y, s, col); break;
            case 'E': glyphLines(G_E, sizeof(G_E), x, y, s, col); break;
            case 'C': glyphLines(G_C, sizeof(G_C), x, y, s, col); break;
            case 'T': glyphLines(G_T, sizeof(G_T), x, y, s, col); break;
            case 'O': glyphLines(G_O, sizeof(G_O), x, y, s, col); break;
            case 'R': glyphLines(G_R, sizeof(G_R), x, y, s, col); break;
            case 'Z': glyphLines(G_Z, sizeof(G_Z), x, y, s, col); break;
            case 'N': glyphLines(G_N, sizeof(G_N), x, y, s, col); break;
        }
    }
}

static void drawTitle() {
    drawWord("VECTOR", 13, 8, 3, C_PINK);
    drawWord("VECTOR", 11, 6, 3, C_CYAN);
    drawWord("ZONE", 32, 35, 3, C_PINK);
    drawWord("ZONE", 30, 33, 3, C_CYAN);
    gfx_fillRect(24, 80, 80, 31, C_K);
    gfx_rect(24, 80, 80, 31, C_CYAND);
    textC(84, "BOT BATTLE", menuSel == 0 ? C_WHITE : C_HAZE);
    textC(92, "LINK BATTLE", menuSel == 1 ? C_WHITE : C_HAZE);
    textC(100, "(E220 LORA RADIO)", C_PINKD);
    int cy = menuSel == 0 ? 84 : 92;
    if (frame & 8) { text35(29, cy, ">", C_SUNY); text35(96, cy, "<", C_SUNY); }
    char buf[20] = "HI ";
    utoa10(buf + 3, saved.hi);
    textC(116, buf, C_SUNO);
}

static void drawShop() {
    gfx_fillRect(6, 14, 116, 104, C_K);
    gfx_rect(6, 14, 116, 104, C_CYAN);
    gfx_rect(8, 16, 112, 100, C_CYAND);
    textC(19, "UPGRADE BAY", C_SUNY);
    char buf[20] = "CREDITS ";
    utoa10(buf + 8, credits);
    textC(27, buf, C_GREEN);
    for (uint8_t i = 0; i < U_COUNT; i++) {
        int y = 37 + i * 10;
        bool sel = i == shopSel;
        if (sel) gfx_fillRect(10, y - 2, 108, 9, C_SKY1);
        text35(13, y, UP_NAME[i], sel ? C_WHITE : C_CYAN);
        uint16_t cost;
        bool maxed = false;
        if (i == U_REPAIR) cost = UP_COST[i][0];
        else {
            for (uint8_t l = 0; l < UP_MAX[i]; l++)
                gfx_fillRect(58 + l * 5, y + 1, 3, 3, l < upl[i] ? C_PINK : C_PINKD);
            maxed = upl[i] >= UP_MAX[i];
            cost = maxed ? 0 : UP_COST[i][upl[i]];
        }
        if (maxed) text35(92, y, "MAX", C_PINKD);
        else { utoa10(buf, cost); text35(114 - text35Width(buf), y, buf, credits >= cost ? C_SUNY : C_PINKD); }
    }
    textC(99, UP_DESC[shopSel], C_HAZE);
    textC(108, "A BUY  START GO", C_CYAND);
}

static void playerName(char *buf, uint8_t id) {   // P1..P4: place in the id order
    buf[0] = 'P'; buf[1] = (char)('1' + placeOf(id)); buf[2] = 0;
}

static void drawLink() {
    gfx_fillRect(10, 26, 108, 76, C_K);
    gfx_rect(10, 26, 108, 76, C_PINK);
    textC(31, "LINK BATTLE", C_SUNY);
    if (linkStage == LS_RADIO) { textC(52, "STARTING RADIO...", C_CYAN); return; }
    if (linkStage == LS_NORADIO) {
        uint8_t n; lora::cfgReply(n);
        textC(42, "NO LINK FOUND", C_RED);
        textC(52, n ? "THE RADIO WON'T TAKE" : "PLUG AN E220 LORA", C_CYAN);
        textC(59, n ? "ITS SETTINGS" : "MODULE INTO THE", C_CYAN);
        if (!n) textC(66, "EXPANSION PORT", C_CYAN);
        textC(90, "A RETRY  B BACK", C_HAZE);
        return;
    }
    textC(40, nPeers ? "PLAYERS" : "LOOKING FOR PLAYERS", C_CYAN);
    // Me, then everyone heard, with their ready state.
    for (uint8_t i = 0; i <= nPeers; i++) {
        int y = 49 + i * 8;
        bool rdy = i ? peers[i - 1].ready : myReady;
        text35(26, y, i ? "PLAYER" : "YOU", i ? C_WHITE : C_SUNY);
        text35(76, y, rdy ? "READY" : "...", rdy ? C_GREEN : C_PINKD);
    }
    if (nPeers && (frame & 16)) textC(83, myReady ? "WAITING FOR ALL" : "A READY", C_SUNY);
    textC(92, myReady ? "A NOT READY  B BACK" : "B BACK", C_HAZE);
}

static void drawVsEnd() {
    gfx_fillRect(14, 28, 100, 66, C_K);
    uint8_t col = winner == 0 ? C_SUNY : winner >= 0xFD ? C_HAZE : tk[winner].mode;
    gfx_rect(14, 28, 100, 66, col);
    char buf[20];
    if (winner == 0) textC2(32, "YOU WIN!", C_SUNY);
    else if (winner == 0xFE) textC2(32, "ALONE", C_HAZE);
    else if (winner == 0xFD) textC2(32, "DRAW", C_HAZE);
    else {
        Peer *q = peerBySlot(winner);
        playerName(buf, q ? q->id : 0); strcat(buf, " WINS");
        textC2(32, buf, col);
    }
    // The tally, mine first.
    int y = 52;
    strcpy(buf, "YOU  "); utoa10(buf + 5, myKills);
    textC(y, buf, C_CYAN); y += 8;
    for (uint8_t i = 0; i < nPeers; i++, y += 8) {
        playerName(buf, peers[i].id); strcat(buf, "  "); utoa10(buf + 4, peers[i].kills);
        textC(y, buf, tk[peers[i].slot].mode);
    }
    if (stateT > 45) textC(86, "A REMATCH  B QUIT", C_HAZE);
}

static void drawOver() {
    gfx_fillRect(14, 34, 100, 58, C_K);
    gfx_rect(14, 34, 100, 58, C_RED);
    textC2(38, "GAME OVER", C_RED);
    char buf[20] = "SCORE ";
    utoa10(buf + 6, score);
    textC(54, buf, C_WHITE);
    strcpy(buf, "REACHED WAVE ");
    utoa10(buf + 13, wave);
    textC(62, buf, C_CYAN);
    if (newHi && (frame & 8)) textC(72, "NEW HIGH SCORE", C_SUNY);
    if (stateT > 30) textC(82, "A CONTINUE", C_HAZE);
}

static void draw() {
    const Tank &p = tk[0];
    if (state == ST_TITLE || state == ST_LINK) {
        // A slow glide over the grid.
        setCamera((wpos)(frame * 3 * SUB / 2), (wpos)(frame * 40), (uint16_t)(isinH((uint16_t)(frame * 60)) / 3), 30 * SUB);
    } else {
        setCamera(p.x, p.z, p.yaw, p.y + 22 * SUB);
    }
    drawSky();
    drawGrid();
    drawWorld();
    if (crackT && state != ST_PLAY && state != ST_DEAD && state != ST_VS) drawCracks();
    switch (state) {
        case ST_TITLE: drawTitle(); break;
        case ST_LINK: drawLink(); break;
        case ST_PLAY: drawHud(); break;
        case ST_VS:
            drawHud();
            if (!tk[0].alive) {
                gfx_fillRect(28, 26, 72, 18, C_K);
                textC(29, "DESTROYED", C_RED);
                char buf[16] = "BACK IN ";
                utoa10(buf + 8, respawnT / 30 + 1);
                textC(37, buf, C_HAZE);
            }
            if (quitAsk) {
                gfx_fillRect(20, 26, 88, 24, C_K);
                gfx_rect(20, 26, 88, 24, C_RED);
                textC(31, "START AGAIN: QUIT", C_RED);
                textC(40, "A: KEEP FIGHTING", C_HAZE);
            }
            break;
        case ST_VSEND: drawVsEnd(); break;
        case ST_PAUSE:
            drawHud();
            gfx_fillRect(24, 26, 80, 32, C_K);
            gfx_rect(24, 26, 80, 32, C_CYAN);
            textC2(34, "PAUSED", C_CYAN);
            textC(48, "START RESUME", C_HAZE);
            break;
        case ST_CLEAR:
            drawHud();
            gfx_fillRect(18, 30, 92, 24, C_K);
            gfx_rect(18, 30, 92, 24, C_GREEN);
            {
                char buf[20] = "WAVE ";
                utoa10(buf + 5, wave);
                strcat(buf, " CLEAR");
                textC(35, buf, C_GREEN);
                strcpy(buf, "+");
                utoa10(buf + 1, 200 + 50 * (uint32_t)wave);
                strcat(buf, " BONUS");
                textC(44, buf, C_SUNY);
            }
            break;
        case ST_SHOP: drawShop(); break;
        case ST_DEAD: drawHud(); break;
        case ST_OVER: drawOver(); break;
    }
    if (crackT && (state == ST_PLAY || state == ST_DEAD || state == ST_VS)) drawCracks();
}

// ------------------------------------------------------------------ entry
void gameSetup() {
    chgame.boot();
    dbg::begin("VZNE 1.0");
    gfx_begin(GFX_DIV2, GFX_12BPP);
    pal::init(PALETTE);
    pal::setCycling(false);
    audio::begin(SOUNDS, sizeof(SOUNDS) / sizeof(SOUNDS[0]));
    save::load(MAGIC, 1, saved);
    chgame.setFrameRate(30);
    makeWorld();
    state = ST_TITLE;
}

void gameLoop() {
    dbg::poll();
    if (!chgame.nextFrame()) return;
    chgame.pollButtons();
    update();
    pal::tick();
    audio::update();
    gfx_wait();
    if (saveDirty) saveDirty = !save::store(MAGIC, 1, saved);
    pal::commit();
    draw();
    gfx_flushAsync();
#ifdef VZ_HOST
    extern void hostTrace(uint16_t, uint8_t, uint8_t, int8_t, uint32_t, uint8_t, uint8_t, int16_t, int16_t, int16_t);
    hostTrace(frame, state, wave, tk[0].hp, score, botsAlive(true), toSpawn, tk[0].y, fuel, tk[0].speed);
#endif
}
