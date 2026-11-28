# LINK TEST

A walk-around tester for the CHGame + Ebyte E220-900T22D link that Vector Zone
uses. Flash it on two (up to four) CHGames with radios and every unit shows,
live, how well it hears each of the others and how well they hear it.

Same wiring as the game (see `Link.h`). `Link.h` and `Link.cpp` here are
copies of the game's radio driver, so if you change one, copy it over.

## Upload

Open `LinkTest/LinkTest.ino` in the Arduino IDE, pick **CHGame Rev0**, and
upload, the same way as the game. With arduino-cli, use the game's command
with `LinkTest` in place of `VectorZone`.

## Buttons

| Button | Does |
|---|---|
| LEFT / RIGHT | page: LIVE, GRAPH, RADIO, LOG, SETUP |
| UP / DOWN | pick the peer (LIVE, GRAPH) or the setting (SETUP) |
| A | SETUP: change the setting |
| B | re-initialise the radio now (logged) |
| START | clear all stats and the log |

## Pages

**LIVE** has one peer per screen.
- The big word at the top is **LINKED**, **GAP** (nothing heard for 0.6 s), or
  **LOST** (more than 2 s, the same point at which the game says LINK LOST).
- **RX/S**: packets heard from the peer in the last second.
- **LOSS 10S / ALL**: packets missed, worked out from gaps in the peer's
  sequence numbers.
- **GAP NOW / MAX**: time since the last packet, and the longest gap so far.
- **DROPOUTS**: how many gaps were longer than 1 s and 2 s.
- **RSSI / NOISE / MARGIN**: signal strength of the peer's packets, the
  channel's noise floor, and how far above the noise the signal is.
- **RTT**: round trip time, there and back.
- **THEY HEAR ME**: the share of *your* packets the peer is getting, as the
  peer reports it. If you hear them but they don't hear you, the problem is
  on your transmit side or their receive side.
- **ME TX/S / FULL**: your send rate, and how many sends were refused because
  the transmit buffer was full.
- **PPM**: clock drift between the two handhelds, shown after about 30 s.
- The bar strip shows the last 60 seconds. Red means nothing was heard that
  second.

**GRAPH** shows the last 60 s of packets per second and RSSI, with the noise
floor as a pink line.

**RADIO** shows the driver's counters: frames, bad CRCs, UART overruns /
noise / framing errors, receive-ring overflows, AUX busy %, "AUX LONG" (AUX
low for more than 150 ms, meaning the module rebooted or hung), and the time
since the module last sent any byte at all.

**LOG** lists, newest first, every join, gap (over 1 s), LOST, BACK (with how
long it was gone), re-init and AUX event, each with its mm:ss time.

**SETUP**
| Setting | Values | Notes |
|---|---|---|
| RATE | 2 / 5 / 10 / 15 / 20 Hz | the game sends 10 Hz |
| TIMING | JITTER / FIXED (OLD GAME) | FIXED is a steady beat, like the game before the fix |
| SIZE | 26 B / 40 B | 40 is the largest frame the driver allows |
| POWER | 10 / 13 / 17 / 22 dBm | the game uses 10 |
| LBT | OFF / ON | the module listens before it talks |
| RSSI | ON + NOISE / OFF | RSSI byte on each packet, noise floor once a second |
| TRANSMIT | ON / OFF (LISTEN) | listen-only unit |
| SOUND | OFF / ALARMS / TICK + ALARMS | tick = a click per packet, good for walking |
| AUTO REINIT | OFF / AFTER 10S QUIET | re-inits the radio when every peer has been silent for 10 s |

POWER, LBT and RSSI (orange) are written to the radio when you leave SETUP,
and the radio keeps them. Vector Zone checks the radio's settings when you
pick LINK BATTLE and writes its own back, so nothing needs undoing.

## Test plan

Each step takes a few minutes. Clear the stats with START before each one,
then check the LOG and LIVE pages afterwards.

1. **Reproduce the old drops.** Set TIMING to FIXED on both units, keep them
   on a table about 2 m apart, and leave them for 10 minutes. If the
   collision explanation is right, you'll see long gaps and LOST/BACK pairs
   in the log, both units dropping at the same moments while LOSS stays near
   zero between dropouts. The PPM figure tells you how slowly they drift:
   the lower it is, the longer each bad stretch lasts.
2. **Confirm the fix.** Same, with TIMING on JITTER. Expect about 10% loss
   spread evenly, with no gaps over 1 s.
3. **Range walk.** JITTER, SOUND set to TICK + ALARMS. Leave one unit put and
   walk away with the other, through walls and outside. Watch RSSI and
   MARGIN fall. Note where the tick turns ragged and where you get LOST.
   Repeat at 22 dBm.
4. **Stuck radio check.** If a unit goes LOST and doesn't come back, before
   touching anything look at its RADIO page:
   - LAST BYTE FROM MODULE keeps climbing and AUX LONG has gone up: the module
     itself stopped (possibly a power dip). Press B. If that brings it back,
     then AUTO REINIT (or the same idea in the game) is a workaround while the
     cause is found.
   - Bytes are still coming in but BAD CRC is climbing: interference or
     collisions.
   - THEY HEAR ME on the other unit has dropped, but this unit still hears
     the other one: this unit's transmit side is the problem.
5. **Load.** RATE 20 Hz, SIZE 40 B, and three or four units if you have them,
   to see where loss starts rising with more traffic.
6. **LBT.** Repeat step 1 (FIXED) with LBT ON to see whether the module's own
   listen-before-talk hides the collisions without the jitter.

Send me photos of the LIVE, RADIO and LOG pages from any test that looks
odd, and say which unit each one is from.
