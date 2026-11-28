// Pico USB <-> E220 LoRa bridge (stand-in for a USB-serial adapter)
// Board: Raspberry Pi Pico / Pico 2 (Earle Philhower arduino-pico core)
//
// Wiring:
//   Pico GP0 (UART0 TX) -> module RXD
//   Pico GP1 (UART0 RX) <- module TXD
//   Pico GP2            -> M0
//   Pico GP3            -> M1
//   Pico GP4            <- AUX (optional, just shown on ~status)
//   Pico 3V3(OUT)       -> VCC   (100uF + 10nF at the module)
//   Pico GND            -> GND
//
// Open the Pico's USB serial port at any baud. Everything you type goes to
// the module; everything the module sends comes back.
//
// Local commands (start a line with ~, not forwarded):
//   ~cfg     M0=M1=1  config mode (send AT commands, e.g. AT+DEVTYPE=?)
//   ~run     M0=M1=0  normal transparent mode
//   ~status  show mode and AUX level
//   ~regs    read registers 00..05 (hex) -- should be 00 00 62 00 41 03
//   ~fix     ping-test settings, regs 00..07 = 00 00 62 03 41 03 00 00:
//            addr 0, 9600 8N1, 2.4k air, 10 dBm, channel 65, transparent, key 0
//   ~game    Vector Zone settings: same but 62.5k air (REG0 = 0x67).
//            Link battle uses this; a 2.4k module can't hear a 62.5k one.
//   ~full    ~game at 22 dBm (for range testing)
//   ~hex     toggle sniffer: decode Vector Zone frames (A5 len type .. crc)
//            instead of printing raw text
//   ~rssion  turn on the RSSI feature once (REG1 bit 5, saved)
//   ~rssi    print ambient noise and last-packet strength (RUN mode only,
//            no mode switch -- switching modes resets the last-packet value)
//
// First-time setup for the partner module:
//   ~cfg
//   AT+DEVTYPE=?        -> should answer E220-900T22D
//   AT+CHANNEL=65       -> 915.125 MHz, saved to the module
//   ~run
// Then press START on the CHGame and watch for "PING 0".

#define PIN_M0  2
#define PIN_M1  3
#define PIN_AUX 4

char lineBuf[64];
uint8_t lineLen = 0;
bool cfgMode = false;
bool hexMode = false;

// --- Vector Zone frame sniffer (A5 len type payload crc8) ---
uint8_t snState = 0, snLen = 0, snType = 0, snPos = 0, snCrc = 0;
uint8_t snData[48];

uint8_t crc8(uint8_t crc, uint8_t b) {
  crc ^= b;
  for (uint8_t i = 0; i < 8; i++) crc = (crc & 0x80) ? (uint8_t)((crc << 1) ^ 0x07) : (uint8_t)(crc << 1);
  return crc;
}

const char* typeName(uint8_t t) {
  switch (t) {
    case 1: return "HELLO"; case 2: return "START"; case 3: return "STATE";
    case 4: return "SHOT";  case 5: return "HIT";   case 6: return "BYE";
  }
  return "?";
}

void sniff(uint8_t b) {
  switch (snState) {
    case 0: if (b == 0xA5) snState = 1; break;
    case 1:
      if (b > 40) { snState = (b == 0xA5) ? 1 : 0; break; }
      snLen = b; snCrc = crc8(0, b); snState = 2; break;
    case 2: snType = b; snCrc = crc8(snCrc, b); snPos = 0; snState = snLen ? 3 : 4; break;
    case 3: snData[snPos++] = b; snCrc = crc8(snCrc, b); if (snPos == snLen) snState = 4; break;
    case 4:
      snState = 0;
      Serial.print(b == snCrc ? "[frame] " : "[BAD CRC] ");
      Serial.print(typeName(snType));
      Serial.print(" len=");
      Serial.print(snLen);
      Serial.print(" :");
      for (uint8_t i = 0; i < snLen; i++) {
        Serial.print(' ');
        if (snData[i] < 0x10) Serial.print('0');
        Serial.print(snData[i], HEX);
      }
      Serial.println();
      if (b != snCrc && b == 0xA5) snState = 1;
      break;
  }
}

void setMode(bool cfg) {
  digitalWrite(PIN_M0, cfg);
  digitalWrite(PIN_M1, cfg);
  cfgMode = cfg;
  delay(20);
  Serial.println(cfg ? "[bridge] CONFIG mode (M0=M1=1)" : "[bridge] RUN mode (M0=M1=0)");
}

void setup() {
  pinMode(PIN_M0, OUTPUT);
  pinMode(PIN_M1, OUTPUT);
  pinMode(PIN_AUX, INPUT_PULLUP);
  digitalWrite(PIN_M0, LOW);
  digitalWrite(PIN_M1, LOW);

  Serial.begin(115200);         // USB CDC
  Serial1.setTX(0);
  Serial1.setRX(1);
  Serial1.begin(9600);          // E220 default and config-mode baud

  delay(1500);
  Serial.println("[bridge] Pico <-> E220 ready. ~cfg / ~run / ~status");
}

// Send a hex register command in config mode and print the reply.
void regCommand(const uint8_t* cmd, uint8_t len) {
  bool wasCfg = cfgMode;
  if (!wasCfg) setMode(true);
  delay(50);
  while (Serial1.available()) Serial1.read();
  Serial1.write(cmd, len);
  Serial1.flush();

  uint8_t resp[16];
  uint8_t n = 0;
  uint32_t t = millis();
  while (n < sizeof(resp) && millis() - t < 300) {
    if (Serial1.available()) resp[n++] = Serial1.read();
  }
  Serial.print("[bridge] reply (");
  Serial.print(n);
  Serial.print(" bytes): ");
  for (uint8_t i = 0; i < n; i++) {
    if (resp[i] < 0x10) Serial.print('0');
    Serial.print(resp[i], HEX);
    Serial.print(' ');
  }
  Serial.println();
  if (n >= 9 && resp[0] == 0xC1) {
    Serial.print("[bridge] channel=");
    Serial.print(resp[7]);
    Serial.print(" REG0=0x");
    Serial.print(resp[5], HEX);
    Serial.print(" REG1=0x");
    Serial.print(resp[6], HEX);
    Serial.print(" REG3=0x");
    Serial.print(resp[8], HEX);
    Serial.println((resp[8] & 0x40) ? " (FIXED-POINT mode!)" : " (transparent)");
  }
  if (!wasCfg) setMode(false);
}

void flushLine() {
  lineBuf[lineLen] = 0;
  if (lineBuf[0] == '~') {
    if      (!strcmp(lineBuf, "~cfg"))    setMode(true);
    else if (!strcmp(lineBuf, "~run"))    setMode(false);
    else if (!strcmp(lineBuf, "~status")) {
      Serial.print("[bridge] mode=");
      Serial.print(cfgMode ? "CONFIG" : "RUN");
      Serial.print(" AUX=");
      Serial.println(digitalRead(PIN_AUX) ? "HI" : "LO");
    }
    else if (!strcmp(lineBuf, "~regs")) {
      const uint8_t rd[] = {0xC1, 0x00, 0x06};
      regCommand(rd, sizeof(rd));
    }
    else if (!strcmp(lineBuf, "~fix")) {
      const uint8_t wr[] = {0xC0, 0x00, 0x08, 0x00, 0x00, 0x62, 0x03, 0x41, 0x03, 0x00, 0x00};
      regCommand(wr, sizeof(wr));
    }
    else if (!strcmp(lineBuf, "~game")) {
      const uint8_t wr[] = {0xC0, 0x00, 0x08, 0x00, 0x00, 0x67, 0x03, 0x41, 0x03, 0x00, 0x00};
      regCommand(wr, sizeof(wr));
    }
    else if (!strcmp(lineBuf, "~hex")) {
      hexMode = !hexMode;
      Serial.println(hexMode ? "[bridge] frame sniffer ON" : "[bridge] frame sniffer OFF");
    }
    else if (!strcmp(lineBuf, "~full")) {
      const uint8_t wr[] = {0xC0, 0x00, 0x08, 0x00, 0x00, 0x67, 0x00, 0x41, 0x03, 0x00, 0x00};
      regCommand(wr, sizeof(wr));
    }
    else if (!strcmp(lineBuf, "~rssion")) {
      // Enable ambient-RSSI reporting: REG1 = 0x23 (10 dBm + bit 5). Saved.
      const uint8_t en[] = {0xC0, 0x03, 0x01, 0x23};
      regCommand(en, sizeof(en));
    }
    else if (!strcmp(lineBuf, "~rssi")) {
      if (cfgMode) setMode(false);
      // In RUN mode: C0 C1 C2 C3 00 02 -> C1 00 02 <noise> <last packet>
      while (Serial1.available()) Serial1.read();
      const uint8_t q[] = {0xC0, 0xC1, 0xC2, 0xC3, 0x00, 0x02};
      Serial1.write(q, sizeof(q));
      Serial1.flush();
      uint8_t r[5]; uint8_t n = 0; uint32_t t = millis();
      while (n < 5 && millis() - t < 300) if (Serial1.available()) r[n++] = Serial1.read();
      if (n == 5 && r[0] == 0xC1) {
        Serial.print("[bridge] ambient noise ");
        Serial.print(-(256 - (int)r[3]));
        Serial.print(" dBm, last packet ");
        if (r[4] == 0) Serial.println("none heard");
        else { Serial.print(-(256 - (int)r[4])); Serial.println(" dBm"); }
      } else {
        Serial.print("[bridge] no RSSI reply (");
        Serial.print(n);
        Serial.println(" bytes)");
      }
    }
    else Serial.println("[bridge] unknown command");
  } else {
    Serial1.print(lineBuf);
    Serial1.print("\r\n");
  }
  lineLen = 0;
}

void loop() {
  while (Serial.available()) {
    char c = Serial.read();
    if (c == '\r' || c == '\n') {
      if (lineLen) flushLine();
    } else if (lineLen < sizeof(lineBuf) - 1) {
      lineBuf[lineLen++] = c;
    }
  }
  while (Serial1.available()) {
    uint8_t b = Serial1.read();
    if (hexMode) sniff(b);
    else Serial.write(b);
  }
}
