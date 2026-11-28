# VECTOR ZONE

A Battlezone-style tank game for the CHGame: wireframe tanks on a synthwave grid
under a striped 80s sun. Hunt waves of bots, spend your points on upgrades
between waves, grab power-ups off the map, and use your jump jets to hop over
shells, climb onto cubes, and hit the flying saucer.

![gameplay](gameplay.gif)

## Controls

| Button | In battle | In menus |
|---|---|---|
| D-pad up / down | drive forward / reverse | move the cursor |
| D-pad left / right | turn | |
| A | fire (hold to keep firing) | choose / buy |
| B | jump jets (hold) | back / leave the shop |
| START | pause | start the next wave (shop) |
| START held 3 s | back to the SD menu (the platform's gesture) | |

## How it plays

- **Bot Battle** is the single-player mode: endless waves of bots. Each wave
  has more tanks, and from wave 3 they lead their shots and heavy tanks
  start showing up.
- **Radar** (top centre) shows tanks in red, heavies in orange, the saucer in
  white and power-ups in green. The sight turns red when a target is lined
  up. A text arrow warns you when the nearest tank is off-screen.
- **Jump jets** burn fuel while B is held, and fuel refills on the ground.
  Enemy shells fly low, so a jump dodges them. You can land on top of cubes.
  The saucer hovers too high to hit from the ground, so jump to shoot it.
- **Armor** is the red pips at the bottom left. When it runs out, the screen
  cracks and the game ends. High score and best wave are saved in flash.

### Enemies

| | Armor | Points | Notes |
|---|---|---|---|
| Tank (red) | 1 | 100 | circles you and dodges |
| Heavy (orange) | 3+ | 250 | slower, bigger, from wave 3 |
| Saucer (white) | 1 | 500 | never shoots; only hittable while jumping |

### Upgrade Bay (between waves, paid with points)

| Upgrade | Levels | Effect |
|---|---|---|
| Armor | 3 | +1 max armor each |
| Cannon | 3 | faster reload (15, 11, 8, 6 frames) |
| Twin Shot | 1 | fires two shells side by side |
| Jump Jets | 3 | +30 fuel each |
| Treads | 2 | higher top speed |
| Repair | any | refills armor (150) |

Clearing a wave pays 200 + 50 × wave points on top of kills.

### Power-ups on the map (green spinning diamonds)

Repair (+1 armor), Rapid Fire (10 s at half reload), Shield (blocks the next
2 hits for 15 s), Overdrive (unlimited jet fuel for 10 s).

## Link Battle (2-4 players over LoRa)

Each CHGame needs an **Ebyte E220-900T22D** radio on the expansion header:

| Module | CHGame header |
|---|---|
| RXD | TX (PA2) |
| TXD | RX (PA3) |
| M0 | GPIO1 (PC0) |
| M1 | GPIO2 (PC3) |
| AUX | GPIO3 (PA0) |
| VCC / GND | 3V3 / GND, with 100 µF + 10 nF across them at the module |

Screw the antenna on before powering it.

1. Pick **LINK BATTLE**. The first time, the game sets the radio up itself
   (915.125 MHz, 62.5k air rate, 10 dBm, saved in the module), which takes
   about two seconds. Nothing to configure by hand.
2. Everyone nearby shows up in the lobby. Press **A** to ready up. When all
   (2-4) are ready, the match starts on every handheld.
3. First to **5 kills** wins. Destroyed tanks come back after 3 seconds at the
   spawn point farthest from everyone. No bots, pickups or shop in a link
   battle: everyone has the same tank.
4. **START** then **START** again quits (A cancels). After a match, A goes
   back to the lobby for a rematch, B to the title.

How it works:
- Each handheld runs the whole battle and owns only its own tank. It sends its
  position ~10 times a second, a message when it fires (everyone flies that
  shell), and a message when **it** gets hit: the victim decides hits, so a
  shell that misses on your screen never kills you.
- Other tanks are drawn from dead reckoning, eased toward each update instead
  of snapping. A tank silent for 2 s disappears ("LINK LOST") and comes back
  by itself as soon as its packets do ("LINK BACK").
- Position updates go out every 2-4 frames at random rather than on a fixed
  beat. The radios don't listen before talking and can't hear while they
  transmit, so on a fixed beat two handhelds whose send times lined up kept
  talking over each other for as long as their clocks stayed in step, which
  could be minutes.
- Each player reports their own kill count, so the score settles even when
  packets get lost; if two players reach 5 at once it's a **draw**.
- The arena is identical on every handheld (fixed world seed), so nothing about
  the world goes over the air.
- `Link.cpp` / `Link.h` are the radio driver, `NetProto.h` the messages.
  `pico_lora_bridge/` turns a Pico + a third E220 into a sniffer:
  `~game` then `~hex` prints every message live.

## Link test tool

`LinkTest/` is a separate sketch for checking the radio link itself: flash it
on two (up to four) CHGames and walk around. Each one shows packets per
second, loss, dropouts, RSSI and noise floor, round trip time, how well the
other unit hears it, and the radio driver's error counters, with a 60 s graph
and an event log. See [LinkTest/README.md](LinkTest/README.md) for the test
plan. Upload it the same way as the game, opening `LinkTest/LinkTest.ino`.

## Upload it

**Arduino IDE:** add this Boards Manager URL in Preferences,
`https://github.com/bateske/CHGame/releases/latest/download/package_chgame_index.json`,
install **CHGame** in Boards Manager, open `VectorZone.ino`, pick the
**CHGame Rev0** board and its port, then Upload. The uploader does the reset
by itself, so no buttons are needed.

**arduino-cli:**

```bash
arduino-cli config add board_manager.additional_urls https://github.com/bateske/CHGame/releases/latest/download/package_chgame_index.json
arduino-cli core update-index && arduino-cli core install CHGame:ch32v
arduino-cli compile -b CHGame:ch32v:rev0:opt=oslto,rtlib=nano,periph=game,usb=uploadonly VectorZone
arduino-cli upload  -b CHGame:ch32v:rev0:opt=oslto,rtlib=nano,periph=game,usb=uploadonly -p <PORT> VectorZone
```

`<PORT>` is the board's serial port, for example `/dev/ttyACM0` or `COM5`.

**On the SD card menu:** copy `VZONE.CHG` into the card's `GAMES/` folder.

The build uses 44.1 KB of the 50.9 KB flash (under 50,432 B, so saving works)
and 14.1 KB of the 18.4 KB RAM. Link Battle accounts for 8.9 KB of that flash:
about 4.1 KB of game code (lobby, match, screens) and 4.9 KB for the radio
driver, most of which is the WCH peripheral library code it pulls in.

## Under the hood

- `Game.cpp` holds the whole game. Integer maths only. The world is a
  4096-unit square that wraps at its edges, stored as `uint16` in 1/16 units,
  so subtracting two positions gives the shortest way round for free.
- Rendering: sky bands and dither, a stars-and-sun backdrop and a mountain
  skyline that turn with your heading, then a ground grid and wireframe
  models. Edges are clipped to the near and far planes in camera space and
  to the screen before `gfx_line`. Past 170 units the grid thins to every
  other line and dims, so the horizon doesn't shimmer.
- 16-colour palette (RGB444), set with `pal::init()`. Hits and kills flash the
  horizon haze with `pal::flash()`.
- Tank 0 is the player and the other slots are bots. In a link battle the
  other slots are the other players, driven from the radio instead of from
  `botUpdate()`, so the rest of the game logic stays the same.
- `Tables.h` is generated by `make_tables.py` (sine, arctangent,
  mountain skyline, stars).
- Save magic `VZNE`, debug hello `VZNE 1.0`. Neither clashes with the casino
  games.

## Testing on a PC

`host/` is a small stand-in for the library (framebuffer, drawing,
buttons, palette) that runs the real `Game.cpp` on a PC and writes frames
as PPM files:

```bash
host/run.sh FRAMES OUTDIR EVERY "5:A,8:,40:UP,100:UP+RIGHT" [SNAP,SNAP]
VZ_AUTO=1 host/run.sh 5400 out 0 "5:A,8:"   # a test pilot plays and shops
```

Its 3x5 font and line drawing are approximations of the library's. It checks
logic and layout, not frame timing.

**Link battle on a PC:** `host/link_host.cpp` stands in for the radio:
each copy of the game is a node on a localhost UDP port. Run two (or up to
four) at once, paced to the same clock, with the test pilot fighting:

```bash
IN="10:DOWN,12:,14:A,16:,40:A,42:"     # LINK BATTLE, then ready up
VZ_NODE=0 VZ_PACE_MS=8 VZ_AUTO=1 host/run.sh 3000 out0 0 "$IN" &
VZ_NODE=1 VZ_PACE_MS=8 VZ_AUTO=1 host/sim    3000 out1 0 "$IN" &
```

`VZ_DROP=20` throws away 20% of messages, and `VZ_MUTE=5,10` silences a node
from 5 s to 10 s after it starts, like a radio outage. `host/run_linktest.sh`
runs LinkTest the same way (use `VZ_PACE_MS=33`, since it runs on real time). Match events print as `NET ...`
lines. This tests the game's side of the protocol, not the radio driver.

## Status

- Not yet run on hardware. The game was built with the CHGame 0.3.0 board
  package and tested in the PC harness above, where the autopilot played
  through wave 7 (wave 5 with the slower tanks), and the shop, pause and game-over screens all ran. Saving
  is stubbed out in the harness, so the high-score save is untested. Frame
  timing on the device is unmeasured: the game targets 30 fps, and a frame
  draws at most about 6,000 line pixels.
- Link Battle runs on two real CHGames (Nov 25). Drops seen in longer tests
  were traced to the fixed send beat (packets colliding for long stretches)
  and to an 8-bit sequence check that threw away good packets after a
  13-25 s silence; both are fixed, but the fix hasn't been run on hardware
  yet. Tanks are 25% slower since Nov 27 (player 72 + 12 per Treads level,
  bots 42 / 30). The build sizes above were measured before these changes,
  and `VZONE.CHG` needs rebuilding.
- In the PC harness, Link Battle has run with 2 and 3 players, up to 20% of
  messages dropped, a 5 s outage (it recovers the moment packets return), and
  a rematch. Every handheld agreed on the winner every time.
