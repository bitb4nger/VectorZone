// VECTOR ZONE: link battle protocol, carried by lora::send()/recv().
//
// Model: every handheld simulates the whole battle locally. Each one is the
// authority for its OWN tank only:
//  * it broadcasts its tank's state ~10 times a second (STATE),
//  * it announces each shell it fires (SHOT); everyone flies that shell,
//  * it decides when IT has been hit and says so (HIT). The victim deciding
//    means a shell that misses on your screen never kills you, which is the
//    fairest rule when packets arrive ~20-60 ms late.
// Remote tanks are drawn by dead reckoning from their last two STATEs and
// eased toward each new STATE instead of snapping.
//
// The arena is the same on every handheld (makeWorld() uses a fixed seed), so
// nothing about the world needs sending. Each player reports their own kill
// count in STATE: the scoreboard is whatever the owners say, so a lost HIT
// can't leave two handhelds disagreeing about the score for long.
//
// All fields little-endian, structs packed. Positions/headings use the same
// units as Game.cpp (wpos = uint16 1/16 units on the wrapping 4096 world,
// headings uint16 = full turn), so they go on the air with no conversion.
#pragma once
#include <stdint.h>

namespace net {

enum : uint8_t {
    VERSION = 1,
    T_HELLO = 0x01,   // lobby beacon, 2 Hz
    T_START = 0x02,   // host -> all: begin the match (repeated for 2 s)
    T_STATE = 0x03,   // my tank, ~10 Hz
    T_SHOT  = 0x04,   // I fired
    T_HIT   = 0x05,   // I was hit (victim-authoritative)
    T_BYE   = 0x06,   // I left the match
};

#pragma pack(push, 1)

struct Hello {          // 6 bytes
    uint8_t id;         // 1..250, random per boot; re-roll on clash
    uint8_t version;    // VERSION; mismatches are ignored, shown on screen
    uint16_t nonce;     // random; same id + different nonce = clash
    uint8_t ready;      // player pressed A in the lobby
    uint8_t wins;       // match wins this session, for the lobby screen
};

enum : uint8_t { MAXPLAYERS = 4 };

struct Start {          // 7 bytes
    uint8_t hostId;     // lowest id in the lobby hosts
    uint8_t killsToWin;
    uint8_t n;          // players in the match, ids[0..n-1] sorted ascending:
    uint8_t ids[MAXPLAYERS];   // a player's place in this list picks spawn point and colour
};

enum : uint8_t {        // State.flags
    F_JUMP   = 1 << 0,  // jets on
    F_DEAD   = 1 << 1,  // wreck / respawning
    F_FIRING = 1 << 2,  // muzzle flash this tick
};

struct State {          // 13 bytes
    uint8_t id;
    uint8_t seq;        // wraps; older-than-last packets are dropped
    uint16_t x, z;      // wpos
    int16_t y;          // height above ground (jump), same units as Tank.y
    uint16_t yaw;
    uint8_t flags;
    uint8_t armor;
    uint8_t kills;      // this player's kills so far (they own the number)
};

struct Shot {           // 10 bytes
    uint8_t id;         // shooter
    uint8_t shot;       // shooter's shell counter, wraps
    uint16_t x, z; int16_t y;   // the tank firing (the muzzle offset is added on arrival)
    uint16_t yaw;       // flight heading
};

struct Hit {            // 4 bytes, sent twice 8 frames apart (receivers ignore the repeat)
    uint8_t victim;
    uint8_t shooter;
    uint8_t shot;       // which shell, so the shooter can remove it
    uint8_t armorLeft;  // 0 = destroyed, shooter scores a kill
};

struct Bye {            // 1 byte
    uint8_t id;
};

#pragma pack(pop)

// Send STATE on frames where (frame % 3) == (id % 3): 10 Hz at 30 fps, with
// different players landing in different frames so their packets collide
// less often (the module has no listen-before-talk enabled).
inline bool stateSlot(uint32_t frame, uint8_t id) { return (frame % 3) == (uint32_t)(id % 3); }

}  // namespace net
