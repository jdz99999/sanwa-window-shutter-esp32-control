#pragma once
// ===========================================================================
//  sanwa_window_shutter.h
//  Sanwa MRX-W30 window shutters -> Home Assistant, via ESP32 + CC1101
// ===========================================================================
//
//  Generates the remote's frames from scratch. There is no learning step and
//  no pairing: you type in the CODE printed on the back of each remote and
//  the firmware builds the correct transmission for it.
//
//  Supports as many shutters as you have. Add rows to SHUTTERS[] below.
//
//  ---------------------------------------------------------------------
//  WILL THIS WORK FOR ME?
//  ---------------------------------------------------------------------
//  You need a Sanwa **MRX-W30** or **MRX-WT30** window shutter remote (Japan).
//  Check the label in the battery compartment for:
//
//      MODEL  MRX-W30
//      CODE   0000ABCD        <- you need this number
//      技適    001-P01162      (MRX-W30) or 001-P01326 (MRX-WT30)
//
//  This will NOT work with the Sanwa RAX-H35 garage remote — same band and
//  modulation class, completely different protocol (1200 baud PWM, not
//  4800 baud NRZ). For that see:
//      https://github.com/jdz99999/sanwa-shutter-esp32-control
//
//  ---------------------------------------------------------------------
//  PROTOCOL (reverse engineered; see README for how)
//  ---------------------------------------------------------------------
//      carrier     426.0375 MHz  (certified channel 1 of 4)
//      channels    426.0375 / 426.0625 / 426.0875 / 426.1125 MHz
//      modulation  2-FSK, deviation +/-2.39 kHz
//      encoding    NRZ, 4800 baud, one cell = 208.333 us
//      power       0.001 W certified
//
//      SUB-PACKET  [47 cells 0101 preamble][80 cell frame][14 cells low]
//      BURST       4 sub-packets, ~117 ms
//      PRESS       [burst: command] 184 ms [burst: 0x0010 terminator]
//
//      Frame, 10 bytes, MSB first:
//        2D | cc cc | KK KK KK KK | 00 | xx xx
//        |    |       |             |    +-- CRC16 poly 0x8005, MSB-first,
//        |    |       |             |        init 0, result XOR 0x88E1
//        |    |       |             +------- constant 0x00
//        |    |       +--------------------- CODE from the label, as hex
//        |    +----------------------------- command
//        +---------------------------------- sync
//
//      Commands are one-hot:  0x0001 open   0x0002 stop   0x0004 close
//                             0x0010 release, sent automatically after each
//
//      The code is FIXED, not rolling. Captures taken four months apart on
//      different hardware are byte-identical.
//
//  ---------------------------------------------------------------------
//  SETUP — do these in order
//  ---------------------------------------------------------------------
//   1. Fill in SHUTTERS[] with the CODE from each remote's label.
//   2. Flash. Confirm the log shows a real CC1101 (VERSION 0x14 or 0x04).
//   3. Run the "Calibrate frequency" button, pressing a remote about once a
//      second within a metre. Put the number it prints into
//      RF_FREQ_OFFSET_HZ and reflash.
//
//      DO NOT SKIP STEP 3. Cheap CC1101 modules are tens of kHz off, and the
//      channel spacing is only 25 kHz — an uncalibrated board transmits into
//      the wrong channel and nothing happens. The board this was developed on
//      needed +39.5 kHz (+93 ppm). Receiving tolerates the error because the
//      channel filter is 58 kHz wide; transmitting does not.
//
//   4. Run "Scan channels" holding each remote, if a shutter does not respond.
//      Most are on channel 1, but the hardware supports four.
//
//  ---------------------------------------------------------------------
//  LEGAL
//  ---------------------------------------------------------------------
//  In Japan, transmitting on 426 MHz with a module that does not carry 技適
//  certification is an offence under the Radio Act (電波法). The approval
//  belongs to the finished remote, not to the CC1101 chip.
//
//  RF_PATABLE is set to 0x60 (~0 dBm = 1 mW), matching the remote's
//  certificate. Do not raise it to 0xC0 (~+10 dBm) — that is ten times the
//  certified limit. Receiving and sweeping are passive and raise no issue.
//
//  Your CODE is a working key to your own shutters. Do not publish it.
// ===========================================================================

#include "esphome.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

// --------------------------- YOUR SHUTTERS ---------------------------------
// code    : the CODE on the back label, written as a hex literal.
//           Label 0000ABCD -> 0x0000ABCD.  Label 00001234 -> 0x00001234.
//           It IS hexadecimal — labels containing A-F exist.
// channel : 0-3, index into RF_CHANNELS. Use 0 unless "Scan channels" says
//           otherwise.
//
// Add as many rows as you have shutters. The entity list in the .yaml must
// match, one cover per row, in the same order.
struct SanwaShutter {
  const char *name;
  uint32_t    code;
  uint8_t     channel;
};

static SanwaShutter SHUTTERS[] = {
  { "shutter_1", 0x00000000, 0 },   // <-- put your CODEs here
  { "shutter_2", 0x00000000, 0 },
  { "shutter_3", 0x00000000, 0 },
};
static const uint8_t N_SHUTTERS = sizeof(SHUTTERS) / sizeof(SHUTTERS[0]);

// ------------------------------- wiring ------------------------------------
#define PIN_CS    5
#define PIN_SCK   18
#define PIN_MOSI  23
#define PIN_MISO  19
#define PIN_GDO0  22       // mandatory. Not interchangeable with GDO2.
#define PIN_GDO2  4        // optional, carrier sense. -1 if not wired.
#define PIN_LED   2        // lit while transmitting. -1 to disable.

// ------------------------------- radio -------------------------------------
#define RF_XOSC_HZ         26000000UL

// >>> SET THIS with the "Calibrate frequency" button. See step 3 above. <<<
#define RF_FREQ_OFFSET_HZ  0

#define RF_PATABLE         0x60   // ~0 dBm = 1 mW. See LEGAL above.
#define RF_DEVIATN         0x04   // ~ +/-2.38 kHz
#define RF_MDMCFG4         0xF7   // narrowest chan BW (58 kHz) | DRATE_E = 7
#define RF_MDMCFG3         0x83   // DRATE_M = 131 -> 4797.9 baud
#define RF_2FSK            true   // false = GFSK
#define RF_INVERT          false  // flip GDO0 -> tone mapping. If everything
                                  // else looks right and nothing moves, try
                                  // true — the receiver's expected polarity
                                  // is not documented.
#define RF_SUSPEND_SCHED   true   // hold off task switching during a burst
#define RF_MIN_TX_GAP_MS   1500   // refuse to retransmit inside this window

// ------------------------------ protocol -----------------------------------
static const uint8_t  SANWA_SYNC       = 0x2D;
static const uint16_t SANWA_CRC_POLY   = 0x8005;
static const uint16_t SANWA_CRC_XOROUT = 0x88E1;

static const uint16_t PREAMBLE_CELLS = 47;
static const uint16_t TAIL_CELLS     = 14;
static const uint8_t  SUBPACKETS     = 4;
static const uint16_t BURST_GAP_MS   = 184;
static const uint32_t CELL_NUM       = 625;   // 1 cell = 625/3 us exactly
static const uint32_t CELL_DEN       = 3;

static const uint16_t CMD_OPEN       = 0x0001;
static const uint16_t CMD_STOP       = 0x0002;
static const uint16_t CMD_CLOSE      = 0x0004;
static const uint16_t CMD_TERMINATOR = 0x0010;

static const double RF_CHANNELS[4] = {
  426.0375, 426.0625, 426.0875, 426.1125
};

// ------------------------- CC1101 register map -----------------------------
enum {
  R_IOCFG2 = 0x00, R_IOCFG0 = 0x02,
  R_PKTCTRL1 = 0x07, R_PKTCTRL0 = 0x08,
  R_FSCTRL1 = 0x0B, R_FSCTRL0 = 0x0C,
  R_FREQ2 = 0x0D, R_FREQ1 = 0x0E, R_FREQ0 = 0x0F,
  R_MDMCFG4 = 0x10, R_MDMCFG3 = 0x11, R_MDMCFG2 = 0x12,
  R_MDMCFG1 = 0x13, R_MDMCFG0 = 0x14, R_DEVIATN = 0x15,
  R_MCSM1 = 0x17, R_MCSM0 = 0x18, R_FOCCFG = 0x19, R_BSCFG = 0x1A,
  R_AGCCTRL2 = 0x1B, R_AGCCTRL1 = 0x1C, R_AGCCTRL0 = 0x1D,
  R_FREND1 = 0x21, R_FREND0 = 0x22,
  R_FSCAL3 = 0x23, R_FSCAL2 = 0x24, R_FSCAL1 = 0x25, R_FSCAL0 = 0x26,
  R_TEST2 = 0x2C, R_TEST1 = 0x2D, R_TEST0 = 0x2E,
  R_PATABLE = 0x3E,
  ST_PARTNUM = 0x30, ST_VERSION = 0x31, ST_RSSI = 0x34,
  ST_MARCSTATE = 0x35, ST_PKTSTATUS = 0x38,
  S_SRES = 0x30, S_SCAL = 0x33, S_SRX = 0x34, S_STX = 0x35, S_SIDLE = 0x36,
};

// ===========================================================================
class SanwaWindowShutter {
 public:
  void begin() {
    pinMode(PIN_CS, OUTPUT);
    pinMode(PIN_SCK, OUTPUT);
    pinMode(PIN_MOSI, OUTPUT);
    pinMode(PIN_MISO, INPUT);
    pinMode(PIN_GDO0, OUTPUT); digitalWrite(PIN_GDO0, LOW);
    if (PIN_GDO2 >= 0) pinMode(PIN_GDO2, INPUT);
    if (PIN_LED >= 0)  pinMode(PIN_LED, OUTPUT);
    digitalWrite(PIN_CS, HIGH);
    digitalWrite(PIN_SCK, LOW);

    reset_();
    configure_(RF_CHANNELS[0]);

    uint8_t ver = sreg_(ST_VERSION);
    ESP_LOGI("sanwa", "CC1101 PARTNUM=0x%02X VERSION=0x%02X",
             sreg_(ST_PARTNUM), ver);
    if (ver == 0x00 || ver == 0xFF) {
      ESP_LOGE("sanwa", "CC1101 NOT DETECTED — check wiring and 3.3V (NOT 5V)");
      return;
    }
    dump_regs();

    if (RF_FREQ_OFFSET_HZ == 0)
      ESP_LOGW("sanwa", "RF_FREQ_OFFSET_HZ is 0 — run 'Calibrate frequency' "
                        "before expecting anything to move");
    for (uint8_t i = 0; i < N_SHUTTERS; i++)
      if (SHUTTERS[i].code == 0)
        ESP_LOGW("sanwa", "%s has no CODE set", SHUTTERS[i].name);
  }

  // ------------------------ frame construction ---------------------------
  static uint16_t crc16(const uint8_t *d, size_t n) {
    uint16_t c = 0;
    for (size_t i = 0; i < n; i++) {
      c ^= (uint16_t)d[i] << 8;
      for (int b = 0; b < 8; b++)
        c = (c & 0x8000) ? (uint16_t)((c << 1) ^ SANWA_CRC_POLY)
                         : (uint16_t)(c << 1);
    }
    return (uint16_t)(c ^ SANWA_CRC_XOROUT);
  }

  static void build_frame(uint8_t *out, uint32_t code, uint16_t cmd) {
    out[0] = SANWA_SYNC;
    out[1] = (uint8_t)(cmd >> 8);
    out[2] = (uint8_t)(cmd);
    out[3] = (uint8_t)(code >> 24);
    out[4] = (uint8_t)(code >> 16);
    out[5] = (uint8_t)(code >> 8);
    out[6] = (uint8_t)(code);
    out[7] = 0x00;
    uint16_t c = crc16(out, 8);
    out[8] = (uint8_t)(c >> 8);
    out[9] = (uint8_t)(c);
  }

  // ---------------------------- transmit ---------------------------------
  void send_raw(uint32_t code, uint16_t cmd, double freq_mhz) {
    if (code == 0) { ESP_LOGW("sanwa", "CODE is 0 — nothing sent"); return; }
    uint32_t now = millis();
    if (last_tx_ms_ && (uint32_t)(now - last_tx_ms_) < RF_MIN_TX_GAP_MS) {
      ESP_LOGW("sanwa", "throttled: last TX %lu ms ago, minimum %u ms",
               (unsigned long)(now - last_tx_ms_), RF_MIN_TX_GAP_MS);
      return;
    }
    last_tx_ms_ = now;

    if (PIN_LED >= 0) digitalWrite(PIN_LED, HIGH);
    configure_(freq_mhz);

    uint8_t f[10];
    build_frame(f, code, cmd);
    ESP_LOGI("sanwa", "TX %.4f MHz code=%08X cmd=%04X frame=%s",
             freq_mhz, code, cmd, hex10_(f).c_str());
    burst_(f);

    if (CMD_TERMINATOR) {
      delay(BURST_GAP_MS);
      build_frame(f, code, CMD_TERMINATOR);
      burst_(f);
    }
    strobe_(S_SIDLE);
    put_(false);
    if (PIN_LED >= 0) digitalWrite(PIN_LED, LOW);
    ESP_LOGI("sanwa", "TX done, %lu ms airtime",
             (unsigned long)(millis() - last_tx_ms_));
  }

  void send(uint8_t i, uint16_t cmd) {
    if (i >= N_SHUTTERS) { ESP_LOGW("sanwa", "bad index %u", i); return; }
    send_raw(SHUTTERS[i].code, cmd, RF_CHANNELS[SHUTTERS[i].channel & 3]);
  }
  void open(uint8_t i)  { send(i, CMD_OPEN); }
  void close(uint8_t i) { send(i, CMD_CLOSE); }
  void stop(uint8_t i)  { send(i, CMD_STOP); }

  void probe(uint32_t code, uint16_t cmd, uint8_t ch) {
    send_raw(code, cmd, RF_CHANNELS[ch & 3]);
  }

  void preview() {
    for (uint8_t i = 0; i < N_SHUTTERS; i++) {
      uint8_t f[10];
      const uint16_t cs[4] = { CMD_OPEN, CMD_STOP, CMD_CLOSE, CMD_TERMINATOR };
      ESP_LOGI("sanwa", "--- %s  code=%08X  ch%u",
               SHUTTERS[i].name, SHUTTERS[i].code, SHUTTERS[i].channel + 1);
      for (int k = 0; k < 4; k++) {
        build_frame(f, SHUTTERS[i].code, cs[k]);
        ESP_LOGI("sanwa", "    cmd %04X -> %s", cs[k], hex10_(f).c_str());
      }
    }
  }

  // ------------------------- calibration ---------------------------------
  //  Sweeps RSSI against frequency and reports the offset your board needs.
  //
  //  This does NOT use the CC1101's FREQEST estimator. FREQEST is clamped by
  //  FOC_LIMIT to +/-BW/2, so on a board that is tens of kHz out it rails and
  //  reports a wrong figure — with the wrong sign, in testing. Sweeping RSSI
  //  is a direct power measurement and cannot be fooled that way.
  //
  //  Press a remote about once a second throughout. It runs several passes
  //  and keeps the best reading per bin, so short bursts are fine.
  void calibrate(int passes = 12) {
    ESP_LOGI("sanwa", "=== CALIBRATE — press a remote repeatedly, ~1/s ===");
    const int NB = 41;                       // +/-100 kHz in 5 kHz steps
    const double base = RF_CHANNELS[0] * 1e6 - 100000.0;
    float best[NB];
    for (int i = 0; i < NB; i++) best[i] = -140.0f;

    configure_rx_();
    for (int p = 0; p < passes; p++) {
      for (int i = 0; i < NB; i++) {
        strobe_(S_SIDLE);
        set_freq_(base + i * 5000.0);
        strobe_(S_SCAL); delayMicroseconds(800);
        strobe_(S_SRX);
        for (int w = 0; w < 20 && marc_() != 0x0D; w++) delay(1);
        delay(3);
        for (int s = 0; s < 6; s++) {
          float r = rssi_();
          if (r > best[i]) best[i] = r;
          delayMicroseconds(500);
        }
        esphome::App.feed_wdt();
      }
    }
    strobe_(S_SIDLE);

    int peak = 0;
    for (int i = 1; i < NB; i++) if (best[i] > best[peak]) peak = i;

    // The channel filter is wider than the step, so a strong carrier gives a
    // plateau rather than a spike. The centroid of everything within 3 dB of
    // the peak locates it far better than the single peak bin.
    double wsum = 0, w = 0;
    for (int i = 0; i < NB; i++) {
      if (best[i] >= best[peak] - 3.0f) {
        double lin = pow(10.0, best[i] / 10.0);
        wsum += lin * (base + i * 5000.0);
        w += lin;
      }
    }
    double centre = (w > 0) ? wsum / w : base + peak * 5000.0;

    for (int i = 0; i < NB; i++) {
      ESP_LOGI("sanwa", "  %.4f MHz : %6.1f dBm %s",
               (base + i * 5000.0) / 1e6, best[i], i == peak ? "<== PEAK" : "");
      esphome::App.feed_wdt();
    }

    int32_t off = (int32_t)(centre - RF_CHANNELS[0] * 1e6);
    ESP_LOGI("sanwa", "=== RESULT ===");
    if (best[peak] < -95.0f) {
      ESP_LOGW("sanwa", "peak is at the noise floor — was a remote pressed?");
    } else {
      ESP_LOGI("sanwa", "  #define RF_FREQ_OFFSET_HZ %d      // %.1f ppm",
               off, (float)off / (float)RF_CHANNELS[0]);
      ESP_LOGI("sanwa", "  (currently %d) — put this in the header, reflash",
               (int)RF_FREQ_OFFSET_HZ);
    }
    configure_(RF_CHANNELS[0]);
  }

  //  Which of the four channels is a remote using? Hold it near the board.
  void scan_channels(uint16_t dwell_ms = 3000) {
    ESP_LOGI("sanwa", "press a remote repeatedly — %u ms per channel", dwell_ms);
    configure_rx_();
    int best_c = -1; float best_r = -140.0f;
    for (int c = 0; c < 4; c++) {
      strobe_(S_SIDLE);
      set_freq_(RF_CHANNELS[c] * 1e6 + RF_FREQ_OFFSET_HZ);
      strobe_(S_SCAL); delayMicroseconds(800);
      strobe_(S_SRX);
      delay(20);
      float peak = -140.0f;
      uint32_t cs = 0, n = 0, t0 = millis();
      while (millis() - t0 < dwell_ms) {
        float r = rssi_();
        if (r > peak) peak = r;
        if (PIN_GDO2 >= 0 ? digitalRead(PIN_GDO2)
                          : ((sreg_(ST_PKTSTATUS) & 0x40) != 0)) cs++;
        n++;
        delay(2);
        esphome::App.feed_wdt();
      }
      strobe_(S_SIDLE);
      uint32_t pct = n ? cs * 100 / n : 0;
      ESP_LOGI("sanwa", "  ch%d %.4f MHz  peak %.1f dBm  carrier %lu%%%s",
               c + 1, RF_CHANNELS[c], peak, (unsigned long)pct,
               (peak > -70.0f || pct > 2) ? "   <== SIGNAL" : "");
      if (peak > best_r) { best_r = peak; best_c = c; }
    }
    if (best_c >= 0)
      ESP_LOGI("sanwa", "strongest: ch%d — set channel = %d in SHUTTERS[]",
               best_c + 1, best_c);
    configure_(RF_CHANNELS[0]);
  }

  void set_invert(bool v) { invert_ = v; ESP_LOGI("sanwa", "invert %s",
                                                 v ? "true" : "false"); }
  bool get_invert() const { return invert_; }

  void dump_regs() {
    ESP_LOGI("sanwa",
             "PKTCTRL0=%02X IOCFG0=%02X MDMCFG4=%02X MDMCFG3=%02X "
             "MDMCFG2=%02X DEVIATN=%02X FREND0=%02X PATABLE=%02X offset=%d",
             rreg_(R_PKTCTRL0), rreg_(R_IOCFG0), rreg_(R_MDMCFG4),
             rreg_(R_MDMCFG3), rreg_(R_MDMCFG2), rreg_(R_DEVIATN),
             rreg_(R_FREND0), rreg_(R_PATABLE), (int)RF_FREQ_OFFSET_HZ);
  }

 private:
  bool invert_ = RF_INVERT;
  uint32_t last_tx_ms_ = 0;

  // ---------------------------- SPI --------------------------------------
  // Bit-banged deliberately: ESPHome does not put the Arduino SPI library on
  // the include path, and this moves only a few hundred bytes per command.
  uint8_t xfer_(uint8_t d) {
    uint8_t r = 0;
    for (int i = 7; i >= 0; i--) {
      digitalWrite(PIN_MOSI, (d >> i) & 1);
      delayMicroseconds(1);
      digitalWrite(PIN_SCK, HIGH);
      delayMicroseconds(1);
      if (digitalRead(PIN_MISO)) r |= (1 << i);
      digitalWrite(PIN_SCK, LOW);
      delayMicroseconds(1);
    }
    return r;
  }
  void sel_()   { digitalWrite(PIN_CS, LOW);  delayMicroseconds(2); }
  void desel_() { digitalWrite(PIN_CS, HIGH); delayMicroseconds(2); }
  void wait_miso_() {
    for (int i = 0; i < 200 && digitalRead(PIN_MISO); i++)
      delayMicroseconds(10);
  }
  void wreg_(uint8_t a, uint8_t v) {
    sel_(); wait_miso_(); xfer_(a); xfer_(v); desel_();
  }
  uint8_t rreg_(uint8_t a) {
    sel_(); wait_miso_(); xfer_(a | 0x80);
    uint8_t v = xfer_(0); desel_(); return v;
  }
  // Status registers need the burst bits and can return garbage while the
  // radio is active (CC1101 errata) — read until two agree.
  uint8_t sreg_(uint8_t a) {
    sel_(); wait_miso_(); xfer_(a | 0xC0); uint8_t v1 = xfer_(0); desel_();
    for (int i = 0; i < 6; i++) {
      sel_(); wait_miso_(); xfer_(a | 0xC0); uint8_t v2 = xfer_(0); desel_();
      if (v2 == v1) return v2;
      v1 = v2;
    }
    return v1;
  }
  void strobe_(uint8_t s) { sel_(); wait_miso_(); xfer_(s); desel_(); }
  uint8_t marc_() { return sreg_(ST_MARCSTATE) & 0x1F; }
  float rssi_() {
    uint8_t raw = sreg_(ST_RSSI);
    int16_t r = (raw >= 128) ? ((int16_t)raw - 256) : (int16_t)raw;
    return (float)r / 2.0f - 74.0f;
  }

  void reset_() {
    desel_(); delayMicroseconds(50);
    sel_();   delayMicroseconds(50);
    desel_(); delayMicroseconds(50);
    strobe_(S_SRES);
    delay(20);
  }

  void set_freq_(double hz) {
    uint32_t w = (uint32_t)(hz / (double)RF_XOSC_HZ * 65536.0 + 0.5);
    wreg_(R_FREQ2, (w >> 16) & 0xFF);
    wreg_(R_FREQ1, (w >> 8) & 0xFF);
    wreg_(R_FREQ0, w & 0xFF);
  }

  void common_() {
    wreg_(R_FSCTRL1,  0x06);
    wreg_(R_FSCTRL0,  0x00);
    wreg_(R_MDMCFG4,  RF_MDMCFG4);
    wreg_(R_MDMCFG3,  RF_MDMCFG3);
    wreg_(R_MDMCFG2,  RF_2FSK ? 0x00 : 0x10);
    wreg_(R_MDMCFG1,  0x22);
    wreg_(R_MDMCFG0,  0xF8);
    wreg_(R_DEVIATN,  RF_DEVIATN);
    wreg_(R_MCSM1,    0x30);
    wreg_(R_MCSM0,    0x18);
    wreg_(R_FOCCFG,   0x16);
    wreg_(R_BSCFG,    0x6C);
    wreg_(R_AGCCTRL2, 0x03);
    wreg_(R_AGCCTRL1, 0x40);
    wreg_(R_AGCCTRL0, 0x91);
    wreg_(R_FREND1,   0x56);
    wreg_(R_FREND0,   0x10);
    wreg_(R_FSCAL3,   0xE9);
    wreg_(R_FSCAL2,   0x2A);
    wreg_(R_FSCAL1,   0x00);
    wreg_(R_FSCAL0,   0x1F);
    wreg_(R_TEST2,    0x81);
    wreg_(R_TEST1,    0x35);
    wreg_(R_TEST0,    0x09);
    wreg_(R_PATABLE,  RF_PATABLE);
  }

  void configure_(double freq_mhz) {
    strobe_(S_SIDLE);
    set_freq_(freq_mhz * 1e6 + RF_FREQ_OFFSET_HZ);
    wreg_(R_IOCFG0,   0x2D);     // GDO0 = async serial data in
    wreg_(R_IOCFG2,   0x0E);     // GDO2 = carrier sense
    wreg_(R_PKTCTRL0, 0x32);     // async serial, infinite length, no CRC
    wreg_(R_PKTCTRL1, 0x00);
    common_();
    strobe_(S_SCAL);
    delay(1);
  }

  void configure_rx_() {
    strobe_(S_SIDLE);
    wreg_(R_IOCFG0,   0x2E);     // high-Z, we are not driving data
    wreg_(R_IOCFG2,   0x0E);     // carrier sense
    wreg_(R_PKTCTRL0, 0x30);     // async, nothing written to the FIFO
    wreg_(R_PKTCTRL1, 0x00);
    common_();
    strobe_(S_SCAL);
    delay(1);
  }

  // ------------------------ cell-accurate TX -----------------------------
  // Deadlines are absolute from one origin, so a late edge costs that cell
  // only and never accumulates.
  static inline void wait_cell_(int64_t t0, uint32_t cell) {
    int64_t target = t0 + ((int64_t)cell * CELL_NUM) / CELL_DEN;
    while (esp_timer_get_time() < target) { }
  }
  inline void put_(bool bit) {
    digitalWrite(PIN_GDO0, (bit != invert_) ? HIGH : LOW);
  }

  void burst_(const uint8_t *frame) {
    strobe_(S_SIDLE);
    put_(false);
    strobe_(S_STX);
    delayMicroseconds(500);              // let the PLL settle

#if RF_SUSPEND_SCHED
    vTaskSuspendAll();
#endif
    int64_t t0 = esp_timer_get_time();
    uint32_t cell = 0;
    for (uint8_t sp = 0; sp < SUBPACKETS; sp++) {
      for (uint16_t i = 0; i < PREAMBLE_CELLS; i++) {
        put_(i & 1);
        wait_cell_(t0, ++cell);
      }
      for (uint8_t by = 0; by < 10; by++)
        for (int8_t b = 7; b >= 0; b--) {
          put_((frame[by] >> b) & 1);
          wait_cell_(t0, ++cell);
        }
      put_(false);
      for (uint16_t i = 0; i < TAIL_CELLS; i++) wait_cell_(t0, ++cell);
    }
    put_(false);
#if RF_SUSPEND_SCHED
    xTaskResumeAll();
#endif
    strobe_(S_SIDLE);
  }

  static std::string hex10_(const uint8_t *f) {
    char b[24];
    snprintf(b, sizeof(b), "%02X%02X%02X%02X%02X%02X%02X%02X%02X%02X",
             f[0], f[1], f[2], f[3], f[4], f[5], f[6], f[7], f[8], f[9]);
    return std::string(b);
  }
};

static SanwaWindowShutter g_sanwa;
