#pragma once
// CC1101 in OOK/async serial mode at 433.92 MHz.
//   TX: ESP8266 drives GDO0 (GPIO5 / D1). Blocks the loop while sending (~1s per button).
//   RX: GDO2 (GPIO4 / D2) feeds ESPHome's remote_receiver, which calls cc_rx_match().
// SPI: CS = D8, SCK = D5, MISO = D6, MOSI = D7. Power the module from 3.3 V only.
#include <SPI.h>
#include <pgmspace.h>
#include "signals.h"

#define CC_CS   15   // D8
#define CC_GDO0 5    // D1

static void cc_strobe(uint8_t s){ digitalWrite(CC_CS,LOW); SPI.transfer(s); digitalWrite(CC_CS,HIGH); }
static void cc_write(uint8_t r, uint8_t v){ digitalWrite(CC_CS,LOW); SPI.transfer(r); SPI.transfer(v); digitalWrite(CC_CS,HIGH); }

// status registers need the burst bit (0xC0) set
static uint8_t cc_status(uint8_t r){ digitalWrite(CC_CS,LOW); SPI.transfer(r|0xC0); uint8_t v=SPI.transfer(0); digitalWrite(CC_CS,HIGH); return v; }

static uint32_t cc_last_tx = 0;   // millis() of the last transmission (RX ignores its own TX)
static int rx_signal = -1;        // SIGNALS[] index of the last recognized remote press, consumed by the YAML interval

static void cc_init(){
  pinMode(CC_CS, OUTPUT); digitalWrite(CC_CS, HIGH);
  pinMode(CC_GDO0, OUTPUT); digitalWrite(CC_GDO0, LOW);
  SPI.begin();
  cc_strobe(0x30); delay(10);            // SRES
  cc_write(0x02, 0x2E);                  // IOCFG0: high-Z, GDO0 is the async TX data input
  cc_write(0x08, 0x30);                  // PKTCTRL0: async serial
  cc_write(0x0D, 0x10); cc_write(0x0E, 0xB0); cc_write(0x0F, 0x71);  // FREQ 433.92 MHz
  cc_write(0x10, 0xF8); cc_write(0x11, 0x83);                        // MDMCFG4/3
  cc_write(0x12, 0x30);                  // MDMCFG2: OOK, no sync
  cc_write(0x15, 0x15);                  // DEVIATN
  cc_write(0x00, 0x0D);                  // IOCFG2: serial data out (RX) -> GDO2 / D2 / GPIO4
  cc_write(0x1B, 0x07); cc_write(0x1C, 0x00); cc_write(0x1D, 0x91);  // AGCCTRL2/1/0: OOK RX, full gain (lowering it lost range)
  cc_write(0x18, 0x14);                  // MCSM0: calibrate when leaving IDLE (to RX or TX)
  cc_write(0x22, 0x11);                  // FREND0: PA_TABLE[1]
  digitalWrite(CC_CS,LOW);               // PATABLE burst: 0x00 (off), 0xC0 (on)
  SPI.transfer(0x7E); SPI.transfer(0x00); SPI.transfer(0xC0);
  digitalWrite(CC_CS,HIGH);
  cc_strobe(0x34);                       // SRX: listen by default
  ESP_LOGI("cc1101", "PARTNUM=0x%02X VERSION=0x%02X (expect 0x00 / 0x14 or 0x04)", cc_status(0x30), cc_status(0x31));
}

// data: positive = carrier on (us), negative = carrier off (us)
static void cc_send(const int32_t* data, uint16_t len){
  cc_strobe(0x36);                       // SIDLE
  cc_strobe(0x35); delay(2);             // STX + settling
  for(uint16_t i=0;i<len;i++){
    int32_t v = pgm_read_dword(&data[i]);
    digitalWrite(CC_GDO0, v > 0 ? HIGH : LOW);
    uint32_t us = v > 0 ? v : -v;
    while(us > 16000){ delayMicroseconds(16000); us -= 16000; }
    delayMicroseconds(us);
  }
  digitalWrite(CC_GDO0, LOW);
  cc_strobe(0x36);
  cc_strobe(0x34);                       // back to RX
  cc_last_tx = millis();
}

// ---- RX: match captured bursts against SIGNALS[] ----
// RX decoding. Every frame = 40 fixed header entries + 12 command bits (mark/space pairs) + stop pulse.
// bit 1 = long mark + short space, bit 0 = short mark + long space.
static bool cc_is_long(int32_t v) { return abs(v) > 490; }

// Returns the SIGNALS index whose command equals val, or -1. The remote flips any combination of the
// bit pairs (5,9), (6,10) and (7,11) depending on its internal state (bit index 0 = first bit sent).
static int cc_lookup(int val) {
  const int COUNT = sizeof(SIGNALS) / sizeof(SIGNALS[0]);
  for (int i = 0; i < COUNT; i++) {
    int sv = 0;
    for (int j = 0; j < 12; j++) sv = (sv << 1) | (cc_is_long(pgm_read_dword(&SIGNALS[i].data[40 + 2 * j])) ? 1 : 0);
    int d = val ^ sv;
    if ((d & ~0x77) == 0 && ((d >> 4) & 7) == (d & 7)) return i;
  }
  return -1;
}

static void cc_rx_match(const std::vector<int32_t> &raw) {
  const int N = 65;
  if ((int) raw.size() < N || millis() - cc_last_tx < 800) return;  // ignore our own TX

  // find the frame start by aligning the fixed 40-entry header
  int off = -1, best_h = 1000;
  for (int o = 0; o <= 8 && o + N <= (int) raw.size(); o++) {
    int h = 0;
    for (int k = 0; k < 40; k++) {
      int32_t a = raw[o + k], b = pgm_read_dword(&SIGNALS[0].data[k]);
      if ((a > 0) != (b > 0) || cc_is_long(a) != cc_is_long(b)) h++;
    }
    if (h < best_h) { best_h = h; off = o; }
  }
  if (best_h > 3) { ESP_LOGD("cc1101", "RX: %d entries, header mismatches=%d -> ignored", (int) raw.size(), best_h); return; }  // noise

  // per-press vote state: a new press starts after 1 s of silence (held buttons keep repeating frames)
  static int ones[12], zeros[12], frames = 0;
  static bool fired = false;
  static uint32_t last_ms = 0;
  if (millis() - last_ms > 1000) { memset(ones, 0, sizeof(ones)); memset(zeros, 0, sizeof(zeros)); frames = 0; fired = false; }
  last_ms = millis();
  if (fired) return;                                 // already handled this press (repeats / held button)

  // bit = 1 when the mark is wider than the space (long mark + short space), else 0
  int val = 0;
  bool readable = true;
  for (int j = 0; j < 12; j++) {
    int32_t m = raw[off + 40 + 2 * j], sp = raw[off + 41 + 2 * j];
    if (m <= 0 || sp >= 0) { readable = false; val <<= 1; continue; }   // phase slip: skip this bit
    int bit = (m > -sp) ? 1 : 0;
    (bit ? ones : zeros)[j]++;
    val = (val << 1) | bit;
  }
  frames++;

  int hit = readable ? cc_lookup(val) : -1;
  const char *how = "single frame";
  if (hit < 0 && frames >= 2) {                      // majority vote over this press's frames
    int voted = 0; bool ok = true;
    for (int j = 0; j < 12; j++) {
      if (ones[j] == zeros[j]) { ok = false; break; }
      voted = (voted << 1) | (ones[j] > zeros[j] ? 1 : 0);
    }
    if (ok) { hit = cc_lookup(voted); val = voted; how = "voted"; }
  }
  if (hit < 0) {
    ESP_LOGD("cc1101", "RX: frame %d code %03X no match (header mismatches=%d)", frames, val, best_h);
    return;
  }
  fired = true;
  ESP_LOGI("cc1101", "RX: %s (code %03X, %s, frame %d)", SIGNALS[hit].name, val, how, frames);
  rx_signal = hit;
}
