// VECTOR ZONE: LoRa link layer. See Link.h for wiring and the why.
#include <Arduino.h>
#include <string.h>
#include "Link.h"

// ------------------------------------------------------------ USART2 rings
// File scope: the interrupt vector looks the handler up by its C name.
static const uint16_t RX_SIZE = 256;   // powers of two
static const uint16_t TX_SIZE = 128;
static volatile uint8_t rxRing[RX_SIZE];
static volatile uint16_t rxHead = 0, rxTail = 0;
static volatile uint8_t txRing[TX_SIZE];
static volatile uint16_t txHead = 0, txTail = 0;
static volatile uint32_t isrRxBytes = 0;
static volatile uint16_t isrOre = 0, isrNe = 0, isrFe = 0, isrRingFull = 0;

extern "C" void USART2_IRQHandler(void) __attribute__((interrupt));
extern "C" void USART2_IRQHandler(void) {
    // RXNEIE also raises this interrupt on an overrun. Reading the status and
    // then the data register clears RXNE, ORE, NE and FE together, so handle
    // all of them here: an overrun left pending would re-enter forever.
    bool rxne = USART_GetFlagStatus(USART2, USART_FLAG_RXNE) != RESET;
    bool ore = USART_GetFlagStatus(USART2, USART_FLAG_ORE) != RESET;
    if (rxne || ore) {
        if (ore) isrOre++;
        if (USART_GetFlagStatus(USART2, USART_FLAG_NE) != RESET) isrNe++;
        if (USART_GetFlagStatus(USART2, USART_FLAG_FE) != RESET) isrFe++;
        uint8_t c = (uint8_t)USART_ReceiveData(USART2);
        if (rxne) {
            isrRxBytes++;
            uint16_t next = (rxHead + 1) & (RX_SIZE - 1);
            if (next != rxTail) { rxRing[rxHead] = c; rxHead = next; }
            else isrRingFull++;
        }
    }
    if (USART_GetITStatus(USART2, USART_IT_TXE) != RESET) {
        if (txHead != txTail) {
            USART_SendData(USART2, txRing[txTail]);
            txTail = (txTail + 1) & (TX_SIZE - 1);
        } else {
            USART_ITConfig(USART2, USART_IT_TXE, DISABLE);
        }
    }
}

namespace lora {

// ------------------------------------------------------------ register map
// REG0 0x67 : UART 9600 8N1, air rate 62.5k (the factory 2.4k is far too slow
//             for game traffic: a 16-byte frame would take over 100 ms).
// REG3 0x03 : transparent mode, no RSSI byte, LBT off, WOR 2000 ms (factory).
static const uint8_t REG0_GAME = 0x67;
static const uint8_t REG3_GAME = 0x03;

static void uartBegin(uint32_t baud) {
    NVIC_DisableIRQ(USART2_IRQn);            // begin() may run again: start clean
    rxHead = rxTail = 0;
    txHead = txTail = 0;
    RCC_APB2PeriphClockCmd(RCC_APB2Periph_GPIOA, ENABLE);
    RCC_APB1PeriphClockCmd(RCC_APB1Periph_USART2, ENABLE);

    GPIO_InitTypeDef g = {0};
    g.GPIO_Pin = GPIO_Pin_2;                 // TX
    g.GPIO_Speed = GPIO_Speed_50MHz;
    g.GPIO_Mode = GPIO_Mode_AF_PP;
    GPIO_Init(GPIOA, &g);
    g.GPIO_Pin = GPIO_Pin_3;                 // RX
    g.GPIO_Mode = GPIO_Mode_IPU;
    GPIO_Init(GPIOA, &g);

    USART_InitTypeDef u = {0};
    u.USART_BaudRate = baud;
    u.USART_WordLength = USART_WordLength_8b;
    u.USART_StopBits = USART_StopBits_1;
    u.USART_Parity = USART_Parity_No;
    u.USART_HardwareFlowControl = USART_HardwareFlowControl_None;
    u.USART_Mode = USART_Mode_Tx | USART_Mode_Rx;
    USART_Init(USART2, &u);

    USART_ITConfig(USART2, USART_IT_RXNE, ENABLE);
    NVIC_EnableIRQ(USART2_IRQn);
    USART_Cmd(USART2, ENABLE);
}

static int rxRead() {
    if (rxHead == rxTail) return -1;
    uint8_t c = rxRing[rxTail];
    rxTail = (rxTail + 1) & (RX_SIZE - 1);
    return c;
}

static void rxFlush() { rxTail = rxHead; }

static uint16_t txFree() {
    return (uint16_t)((txTail - txHead - 1) & (TX_SIZE - 1));
}

static void txPush(const uint8_t *p, uint16_t n) {
    for (uint16_t i = 0; i < n; i++) {
        txRing[txHead] = p[i];
        txHead = (txHead + 1) & (TX_SIZE - 1);
    }
    USART_ITConfig(USART2, USART_IT_TXE, ENABLE);
}

static void txDrain() {
    uint32_t t = millis();
    while (txHead != txTail && millis() - t < 200) {}
    while (USART_GetFlagStatus(USART2, USART_FLAG_TC) == RESET && millis() - t < 200) {}
}

// ------------------------------------------------------------ mode pins
// M0 = PC0 (Arduino is fine), M1 = PC3 (Arduino left it floating: WCH lib),
// AUX = PA0 with pull-up (never pull AUX low at power-up: upgrade mode).
static void pinsInit() {
    pinMode(PC0, OUTPUT);
    digitalWrite(PC0, LOW);
    RCC_APB2PeriphClockCmd(RCC_APB2Periph_GPIOC, ENABLE);
    GPIO_InitTypeDef g = {0};
    g.GPIO_Pin = GPIO_Pin_3;
    g.GPIO_Speed = GPIO_Speed_50MHz;
    g.GPIO_Mode = GPIO_Mode_Out_PP;
    GPIO_Init(GPIOC, &g);
    GPIO_WriteBit(GPIOC, GPIO_Pin_3, Bit_RESET);
    pinMode(PA0, INPUT_PULLUP);
}

bool busy() { return digitalRead(PA0) == LOW; }
bool txIdle() { return txHead == txTail && USART_GetFlagStatus(USART2, USART_FLAG_TC) != RESET; }

static void waitIdle(uint16_t ms) {
    uint32_t t = millis();
    while (busy() && millis() - t < ms) {}
}

static void setMode(bool config) {
    waitIdle(500);
    GPIO_WriteBit(GPIOC, GPIO_Pin_3, config ? Bit_SET : Bit_RESET);
    digitalWrite(PC0, config ? HIGH : LOW);
    delay(15);
    waitIdle(500);
}

// ------------------------------------------------------------ config
static uint8_t cfgBuf[11];
static uint8_t cfgLen = 0;
static Status st = OFF;
static bool rssiOn = false;

const uint8_t *cfgReply(uint8_t &len) { len = cfgLen; return cfgBuf; }

static bool regCommand(const uint8_t *cmd, uint8_t len, uint8_t replyLen) {
    waitIdle(500);
    delay(50);                               // quiet gap: back-to-back -> FF FF FF
    rxFlush();
    txPush(cmd, len);
    txDrain();
    cfgLen = 0;
    uint32_t t = millis();
    while (cfgLen < replyLen && millis() - t < 300) {
        int c = rxRead();
        if (c >= 0) cfgBuf[cfgLen++] = (uint8_t)c;
    }
    return cfgLen == replyLen && cfgBuf[0] == 0xC1;
}

static void resetCounters();

Status begin(Power power) {
    Config c = { power, false, false, false };
    return begin(c);
}

Status begin(const Config &cfg) {
    st = OFF;
    resetCounters();
    rssiOn = false;
    pinsInit();
    uartBegin(9600);                         // config mode is always 9600 8N1
    delay(100);
    waitIdle(1000);

    // REG1: sub-packet 200 bytes, ambient-noise reads (bit 5), power.
    // REG3: RSSI byte (bit 7), LBT (bit 4), plus the game's transparent mode.
    const uint8_t reg1 = (uint8_t)(cfg.power | (cfg.noise ? 0x20 : 0x00));
    const uint8_t reg3 = (uint8_t)(REG3_GAME | (cfg.rssiByte ? 0x80 : 0x00) | (cfg.lbt ? 0x10 : 0x00));
    const uint8_t want[6] = {0x00, 0x00, REG0_GAME, reg1, CHANNEL, reg3};

    setMode(true);
    const uint8_t rd[] = {0xC1, 0x00, 0x06};
    bool answered = regCommand(rd, sizeof(rd), 9);
    bool ok = answered && memcmp(&cfgBuf[3], want, 6) == 0;
    if (!ok && (answered || cfgLen > 0)) {
        // One saved write of registers 00..07 (encryption key 06-07 = 0).
        uint8_t wr[11] = {0xC0, 0x00, 0x08};
        memcpy(&wr[3], want, 6);
        wr[9] = 0x00;
        wr[10] = 0x00;
        ok = regCommand(wr, sizeof(wr), 11) && memcmp(&cfgBuf[3], want, 6) == 0;
    }
    bool anyReply = cfgLen > 0;
    setMode(false);                          // module reboots here

    if (!ok) {
        st = anyReply ? CFG_FAIL : NO_RADIO;
        return st;
    }

    // The first packet after leaving config mode is lost: settle, then burn
    // a throwaway (three zero bytes; receivers' parsers skip them).
    delay(1000);
    waitIdle(500);
    const uint8_t junk[3] = {0, 0, 0};
    txPush(junk, sizeof(junk));
    txDrain();
    delay(100);
    rxFlush();
    resetCounters();
    rssiOn = cfg.rssiByte;
    st = READY;
    return st;
}

Status status() { return st; }

uint32_t chipId() {
    const volatile uint32_t *uid = (const volatile uint32_t *)0x1FFFF7E8;   // ESIG unique id
    return uid[0] ^ (uid[1] * 2654435761u) ^ (uid[2] * 40503u);
}
uint32_t entropy() { return chipId() ^ micros(); }

// ------------------------------------------------------------ framing
static const uint8_t SYNC = 0xA5;

static uint8_t crc8(uint8_t crc, uint8_t b) {   // CRC-8/ATM, poly 0x07
    crc ^= b;
    for (uint8_t i = 0; i < 8; i++) crc = (crc & 0x80) ? (uint8_t)((crc << 1) ^ 0x07) : (uint8_t)(crc << 1);
    return crc;
}

static Stats sts;
static uint8_t pState = 0, pLen = 0, pType = 0, pPos = 0, pCrc = 0;
static uint8_t pData[MAX_PAYLOAD];
static uint8_t qState = 0, qNoise = 0;      // ambient-noise reply matcher
static bool qFresh = false;
static uint32_t qAt = 0;
static int16_t qFloor = 0, qLast = 0;

static void resetCounters() {
    memset(&sts, 0, sizeof(sts));
    noInterrupts();
    isrRxBytes = 0; isrOre = isrNe = isrFe = isrRingFull = 0;
    interrupts();
    pState = 0; qState = 0; qFresh = false; qAt = 0;
}

const Stats &stats() {
    sts.rxBytes = isrRxBytes;
    sts.uartOverrun = isrOre; sts.uartNoise = isrNe; sts.uartFraming = isrFe;
    sts.rxRingFull = isrRingFull;
    return sts;
}

static int16_t rssiDbm(uint8_t raw) { return (int16_t)raw - 256; }   // E220: dBm = -(256 - value)

void queryNoise() {
    if (st != READY || qAt) return;
    // C0 C1 C2 C3 + start 00 + length 02: ambient noise, last packet's RSSI.
    // The module answers C1 00 02 noise last, mixed into the receive stream.
    static const uint8_t q[6] = {0xC0, 0xC1, 0xC2, 0xC3, 0x00, 0x02};
    if (txFree() < sizeof(q)) return;
    txPush(q, sizeof(q));
    qState = 0;
    qAt = millis() | 1;
}

bool noise(int16_t &floorDbm, int16_t &lastPacketDbm) {
    if (qAt && millis() - qAt > 300) { qAt = 0; qState = 0; }   // no answer
    if (!qFresh) return false;
    qFresh = false;
    floorDbm = qFloor; lastPacketDbm = qLast;
    return true;
}

bool send(uint8_t type, const void *payload, uint8_t len) {
    if (st != READY || len > MAX_PAYLOAD) return false;
    if (txFree() < (uint16_t)len + 4) { sts.txFull++; return false; }
    uint8_t buf[MAX_PAYLOAD + 4];
    buf[0] = SYNC;
    buf[1] = len;
    buf[2] = type;
    memcpy(buf + 3, payload, len);
    uint8_t c = 0;
    for (uint8_t i = 1; i < len + 3; i++) c = crc8(c, buf[i]);
    buf[len + 3] = c;
    txPush(buf, len + 4);
    sts.txFrames++;
    return true;
}

// Parser state survives between calls: frames can straddle radio packets.
// With Config.rssiByte the module adds one RSSI byte after each radio
// packet; LinkTest sends one frame per packet, so it follows the CRC.
bool recv(Frame &out) {
    int c;
    while ((c = rxRead()) >= 0) {
        uint8_t b = (uint8_t)c;
        if (qAt && pState == 0) {                     // waiting on a noise reply: C1 00 02 n l
            static const uint8_t HDR[3] = {0xC1, 0x00, 0x02};
            if (qState < 3) {
                if (b == HDR[qState]) { qState++; continue; }
                qState = (b == HDR[0]) ? 1 : 0;
                if (qState) continue;
            } else if (qState == 3) { qNoise = b; qState = 4; continue; }
            else {
                qFloor = rssiDbm(qNoise); qLast = rssiDbm(b);
                qFresh = true; qAt = 0; qState = 0;
                continue;
            }
        }
        switch (pState) {
            case 0:                                   // hunt for sync
                if (b == SYNC) pState = 1;
                break;
            case 1:                                   // length
                if (b > MAX_PAYLOAD) { pState = (b == SYNC) ? 1 : 0; break; }
                pLen = b; pCrc = crc8(0, b); pState = 2;
                break;
            case 2:                                   // type
                pType = b; pCrc = crc8(pCrc, b); pPos = 0;
                pState = pLen ? 3 : 4;
                break;
            case 3:                                   // payload
                pData[pPos++] = b; pCrc = crc8(pCrc, b);
                if (pPos == pLen) pState = 4;
                break;
            case 4:                                   // crc
                pState = 0;
                if (b == pCrc) {
                    out.type = pType;
                    out.len = pLen;
                    out.rssi = 0;
                    memcpy(out.data, pData, pLen);
                    sts.rxFrames++;
                    if (rssiOn) { pState = 5; break; }   // deliver once the RSSI byte is in
                    return true;
                }
                sts.rxBadCrc++;
                if (b == SYNC) pState = 1;
                break;
            case 5:                                   // RSSI byte after the packet
                pState = 0;
                out.type = pType;
                out.len = pLen;
                out.rssi = rssiDbm(b);
                memcpy(out.data, pData, pLen);
                return true;
        }
    }
    return false;
}

}  // namespace lora
