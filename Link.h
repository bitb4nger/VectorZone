// VECTOR ZONE: LoRa link layer for the CHGame expansion port.
//
// Radio: Ebyte E220-900T22D in transparent mode, wired to the CHGame header:
//   TX (PA2) -> RXD   RX (PA3) <- TXD   GPIO1 (PC0) -> M0   GPIO2 (PC3) -> M1
//   GPIO3 (PA0) <- AUX   3V3 -> VCC   GND -> GND
//   (100uF electrolytic + 10nF ceramic across VCC/GND at the module.)
//
// Everything learned from the bench tests (Nov 2026) is baked in here:
//  * The CHGame core compiles HardwareSerial out (Peripherals = game), so this
//    file drives USART2 itself: RX and TX both interrupt-driven, so sending a
//    frame never stalls the 30 fps loop.
//  * digitalWrite() on PC3 leaves the pin floating, which strands the module
//    in WOR-receive mode (config works, radio never transmits). M1 is driven
//    through the WCH GPIO library instead.
//  * Settings are written with ONE saved 8-register command (C0 00 08 ...),
//    only when they differ, with 50 ms quiet gaps between config commands.
//    Separate writes (e.g. the key on its own) reset the module to factory.
//  * The first over-the-air packet after leaving config mode gets lost, so
//    begin() settles for 1 s and burns a throwaway packet.
//  * Leaving config mode resets the module; AUX is low while it reboots.
//
// Frames on the air: A5 len type payload[len] crc8. One frame is well under
// the module's 200-byte packet limit. The parser resyncs on the A5 byte and
// drops anything whose CRC fails, so split or merged radio packets are fine.
#pragma once
#include <stdint.h>

namespace lora {

enum : uint8_t {
    MAX_PAYLOAD = 40,
    CHANNEL     = 65,      // 850.125 + 65 = 915.125 MHz (US 902-928 band)
};

// Transmit power (REG1 low bits). 22 dBm radios a meter apart can overload
// each other's receivers, so bench play defaults to 10 dBm.
enum Power : uint8_t { P22DBM = 0x00, P17DBM = 0x01, P13DBM = 0x02, P10DBM = 0x03 };

enum Status : uint8_t {
    OFF,        // begin() not called yet
    READY,      // radio answered, settings match
    NO_RADIO,   // nothing answered on the UART (no module, or wiring)
    CFG_FAIL,   // module answered but would not take the settings
};

struct Frame {
    uint8_t type;
    uint8_t len;
    int16_t rssi;       // dBm of the radio packet it came in, 0 = unknown (Config.rssiByte off)
    uint8_t data[MAX_PAYLOAD];
};

// Radio settings beyond the game's defaults; LinkTest uses these.
struct Config {
    Power power;
    bool lbt;           // module listens before talking (REG3 bit 4)
    bool rssiByte;      // module appends an RSSI byte to every received packet (REG3 bit 7)
    bool noise;         // allow ambient-noise reads with queryNoise() (REG1 bit 5)
};

// Configures the radio (2.4k -> 62.5k air rate, channel, power) and returns
// READY when it can be used. Blocks for about 1.5 s; call it from a
// "searching for link" screen, not mid-game. Safe to call again to re-init:
// the rings, parser and counters start over.
Status begin(Power power = P10DBM);
Status begin(const Config &cfg);
Status status();

// Queues one frame for sending. Returns false if the payload is too long or
// the transmit buffer is full (the frame is dropped, never half-sent).
bool send(uint8_t type, const void *payload, uint8_t len);

// Pops one received, CRC-checked frame. Call until it returns false.
bool recv(Frame &out);

// True while the module is busy transmitting or rebooting (AUX low).
bool busy();
// True when every queued byte has left the UART.
bool txIdle();

// Ambient-noise read (needs Config.noise). queryNoise() sends the request;
// the reply is picked out of the receive stream by recv(), so keep calling
// recv(). noise() returns true once, when a fresh reading has arrived.
void queryNoise();
bool noise(int16_t &floorDbm, int16_t &lastPacketDbm);

// Counters for a debug/link screen. Reset by begin().
struct Stats {
    uint32_t rxBytes;       // bytes from the module, any kind
    uint16_t txFrames;      // frames queued
    uint16_t txFull;        // frames refused: transmit buffer full
    uint16_t rxFrames;      // good frames
    uint16_t rxBadCrc;      // frames that failed the CRC (collisions, noise)
    uint16_t uartOverrun;   // byte lost before the interrupt read it
    uint16_t uartNoise;     // UART noise flag
    uint16_t uartFraming;   // UART framing error (baud mismatch, glitches)
    uint16_t rxRingFull;    // byte lost: the game didn't call recv() often enough
};
const Stats &stats();

// Raw config reply from begin(), for showing on screen when it fails.
const uint8_t *cfgReply(uint8_t &len);

// Something different on every handheld, for picking player ids: the chip's
// 96-bit unique id mixed with the microsecond clock.
uint32_t entropy();
// The chip's unique id alone: the same on every boot of one handheld.
uint32_t chipId();

}  // namespace lora
