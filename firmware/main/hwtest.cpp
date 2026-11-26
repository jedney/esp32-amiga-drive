// hwtest.cpp - see hwtest.h. TEMPORARY: rough bring-up tests, to be replaced by the real drivers.
#include "hwtest.h"

#include <esp_app_desc.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>

#include "app.h"
#include "console.h"
#include "esp_heap_caps.h"
#include "media.h"
#include "driver/i2s_std.h"
#include "driver/sdspi_host.h"
#include "driver/spi_master.h"
#include "esp_vfs_fat.h"
#include "pins.h"
#include "sd_protocol_defs.h"
#include "sdmmc_cmd.h"

namespace hwtest {

namespace {

void result(const char *name, bool pass, const char *why) {
  CONSOLE.printf("HWTEST %s %s: %s\n", name, pass ? "PASS" : "FAIL", why);
}

// ------------------------------------------------------------------ amplifier (MAX98357A, I2S)
constexpr uint32_t RATE = 22050;

// Plays a sine of `freq` Hz for `ms`, its amplitude (0..1) given by env(t, total) at each sample.
// Stereo with L = R: a GPIO-driven SD_MODE selects the left slot only (DESIGN §10).
bool tone(float freq, uint32_t ms, float (*env)(float t, float total)) {
  i2s_chan_handle_t tx = nullptr;
  i2s_chan_config_t cc = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_AUTO, I2S_ROLE_MASTER);
  cc.auto_clear = true;  // underrun -> silence, not a repeated buffer
  if (i2s_new_channel(&cc, &tx, nullptr) != ESP_OK) return false;
  i2s_std_config_t sc = {
      .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(RATE),
      .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
      .gpio_cfg = {.mclk = I2S_GPIO_UNUSED,
                   .bclk = pins::I2S_BCLK,
                   .ws = pins::I2S_LRC,
                   .dout = pins::I2S_DOUT,
                   .din = I2S_GPIO_UNUSED,
                   .invert_flags = {}},
  };
  if (i2s_channel_init_std_mode(tx, &sc) != ESP_OK || i2s_channel_enable(tx) != ESP_OK) {
    i2s_del_channel(tx);
    return false;
  }
  static int16_t buf[256 * 2];
  size_t done;
  auto silence = [&](uint32_t frames) {
    memset(buf, 0, sizeof buf);
    while (frames) {
      const uint32_t n = frames < 256 ? frames : 256;
      i2s_channel_write(tx, buf, n * 4, &done, 1000);
      frames -= n;
    }
  };
  silence(RATE * 30 / 1000);  // clocks running before the amp wakes: no pop
  gpio_set_level(pins::AMP_SD, 1);
  silence(RATE * 10 / 1000);

  const uint32_t total = RATE * ms / 1000;
  const float totalS = ms / 1000.0f, step = 2.0f * (float)M_PI * freq / RATE;
  float phase = 0;
  for (uint32_t i = 0; i < total;) {
    const uint32_t n = total - i < 256 ? total - i : 256;
    for (uint32_t k = 0; k < n; k++, i++) {
      const float a = env((float)i / RATE, totalS);
      const int16_t s = (int16_t)lrintf(32767.0f * a * sinf(phase));
      phase += step;
      if (phase > 2.0f * (float)M_PI) phase -= 2.0f * (float)M_PI;
      buf[2 * k] = buf[2 * k + 1] = s;
    }
    i2s_channel_write(tx, buf, n * 4, &done, 1000);
  }
  silence(RATE * 100 / 1000);  // longer than the DMA queue (~65 ms): the tone has played out
  gpio_set_level(pins::AMP_SD, 0);
  i2s_channel_disable(tx);
  i2s_del_channel(tx);
  return true;
}

// 0 -> 100 % over the first half, 100 % -> 0 over the second.
float slide(float t, float total) {
  const float h = total / 2;
  return t < h ? t / h : (total - t) / h;
}
float chirpLevel(float, float) { return 0.3f; }
void chirp() { tone(1760, 100, chirpLevel); }

void testBeep() {
  CONSOLE.println("amp: 3 s, 880 Hz, volume 0 -> 100 % over 1.5 s, then back to 0");
  const bool ok = tone(880, 3000, slide);
  pins::idle();
  result("beep", ok, ok ? "played (listen: silent -> loud -> silent, no pops)" : "I2S channel setup failed");
}

// ------------------------------------------------------------------ SD card (SPI2)
sdmmc_card_t *sdCard = nullptr;

// Mounts the card at /sd with the SPI clock at `khz`; prints the reason on failure.
bool sdMount(int khz) {
  spi_bus_config_t bus = {};
  bus.mosi_io_num = pins::SD_MOSI;
  bus.miso_io_num = pins::SD_MISO;
  bus.sclk_io_num = pins::SD_SCK;
  bus.quadwp_io_num = -1;
  bus.quadhd_io_num = -1;
  bus.max_transfer_sz = 32 * 1024;
  gpio_set_pull_mode(pins::SD_MISO, GPIO_PULLUP_ONLY);
  esp_err_t e = spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_CH_AUTO);
  if (e != ESP_OK) { CONSOLE.printf("sd: spi bus: %s\n", esp_err_to_name(e)); return false; }
  sdmmc_host_t host = SDSPI_HOST_DEFAULT();
  host.slot = SPI2_HOST;
  host.max_freq_khz = khz;
  sdspi_device_config_t slot = SDSPI_DEVICE_CONFIG_DEFAULT();
  slot.gpio_cs = pins::SD_CS;
  slot.host_id = SPI2_HOST;
  esp_vfs_fat_mount_config_t mc = VFS_FAT_MOUNT_DEFAULT_CONFIG();
  mc.format_if_mount_failed = false;
  mc.max_files = 4;
  e = esp_vfs_fat_sdspi_mount("/sd", &host, &slot, &mc, &sdCard);
  if (e != ESP_OK) {
    CONSOLE.printf("sd: mount failed: %s\n", esp_err_to_name(e));
    spi_bus_free(SPI2_HOST);
    pins::idle();
    return false;
  }
  return true;
}
void sdUnmount() {
  esp_vfs_fat_sdcard_unmount("/sd", sdCard);
  sdCard = nullptr;
  spi_bus_free(SPI2_HOST);
  pins::idle();
}

// Copies the four Deluxe Paint images from flash to the card and reads them back, timing the
// SD part only. Data moves through a 32 KB DMA-capable buffer in internal RAM (the SD driver
// would otherwise bounce a PSRAM buffer one 512-byte sector at a time).
void benchSd(int khz, bool force) {
  const char *name = "sdbench";
  constexpr size_t CHUNK = 32 * 1024;
  constexpr size_t MAXF = 1024 * 1024;
  uint8_t *chunk = (uint8_t *)heap_caps_malloc(CHUNK, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
  uint8_t *src = (uint8_t *)heap_caps_malloc(MAXF, MALLOC_CAP_SPIRAM);
  if (!chunk || !src) {
    free(chunk);
    free(src);
    result(name, false, "out of memory");
    return;
  }
  if (!sdMount(khz)) { free(chunk); free(src); result(name, false, "mount failed"); return; }
  CONSOLE.printf("sdbench: card: SCR sd_spec %u, CSD command classes 0x%03X (SWITCH %s), CSD tr_speed %d, "
                 "negotiated max %d kHz\n",
                 (unsigned)sdCard->scr.sd_spec, sdCard->csd.card_command_class,
                 (sdCard->csd.card_command_class & SD_CSD_CCC_SWITCH) ? "yes" : "no", sdCard->csd.tr_speed,
                 (int)sdCard->max_freq_khz);
  if (force && sdCard->real_freq_khz < khz) {
    // Out of spec: the card did not enter high-speed mode. For measurement only.
    if (sdspi_host_set_card_clk(sdCard->host.slot, khz) == ESP_OK)
      sdspi_host_get_real_freq(sdCard->host.slot, &sdCard->real_freq_khz);
    CONSOLE.println("sdbench: FORCED clock (out of spec: the card is not in high-speed mode)");
  }
  CONSOLE.printf("sdbench: SPI clock asked %d kHz, actual %d kHz\n", khz, sdCard->real_freq_khz);

  const char *why = "ok";
  uint64_t wUs = 0, rUs = 0, bytes = 0;
  int files = 0;
  for (int d = 1; d <= 4 && !strcmp(why, "ok"); d++) {
    char from[48], to[32];
    snprintf(from, sizeof from, "/images/dp5.2_%d.adf", d);
    snprintf(to, sizeof to, "/sd/dp5.2_%d.adf", d);
    FILE *f = fopen(media::fullPath(from).c_str(), "rb");
    if (!f) { why = "cannot open a source image in flash"; break; }
    const size_t n = fread(src, 1, MAXF, f);
    fclose(f);

    int64_t t0 = esp_timer_get_time();
    int fd = open(to, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) { why = "cannot create on the card"; break; }
    for (size_t o = 0; o < n && !strcmp(why, "ok"); o += CHUNK) {
      const size_t k = n - o < CHUNK ? n - o : CHUNK;
      memcpy(chunk, src + o, k);
      if (write(fd, chunk, k) != (ssize_t)k) why = "write failed";
    }
    if (fsync(fd) != 0 || close(fd) != 0) why = "fsync/close failed";
    const int64_t w = esp_timer_get_time() - t0;
    if (strcmp(why, "ok")) break;

    t0 = esp_timer_get_time();
    fd = open(to, O_RDONLY);
    if (fd < 0) { why = "cannot reopen on the card"; break; }
    size_t got = 0;
    bool same = true;
    for (ssize_t k; (k = read(fd, chunk, CHUNK)) > 0; got += k)
      if (got + k > n || memcmp(chunk, src + got, k)) same = false;
    close(fd);
    const int64_t r = esp_timer_get_time() - t0;
    if (!same || got != n) { why = "read-back differs"; break; }

    CONSOLE.printf("sdbench: %s %u bytes: write %lld ms (%.0f KB/s), read %lld ms (%.0f KB/s), verified\n", from,
                   (unsigned)n, w / 1000, n / 1.024 / (w / 1000.0), r / 1000, n / 1.024 / (r / 1000.0));
    wUs += w;
    rUs += r;
    bytes += n;
    files++;
  }
  for (int d = 1; d <= 4; d++) {
    char to[32];
    snprintf(to, sizeof to, "/sd/dp5.2_%d.adf", d);
    unlink(to);
  }
  if (files) {
    CONSOLE.printf("sdbench @ %d kHz: %d files, %.0f KB. Average per file: write %.0f ms, read %.0f ms. "
                   "Throughput: write %.0f KB/s, read %.0f KB/s\n",
                   sdCard->real_freq_khz, files, bytes / 1024.0, wUs / 1000.0 / files, rUs / 1000.0 / files,
                   bytes / 1.024 / (wUs / 1000.0), bytes / 1.024 / (rUs / 1000.0));
  }
  sdUnmount();
  free(chunk);
  free(src);
  const bool pass = !strcmp(why, "ok") && files == 4;
  result(name, pass, pass ? "4 images written, read back, verified and deleted" : why);
}

void testSd() {
  const char *name = "sd";
  spi_bus_config_t bus = {};
  bus.mosi_io_num = pins::SD_MOSI;
  bus.miso_io_num = pins::SD_MISO;
  bus.sclk_io_num = pins::SD_SCK;
  bus.quadwp_io_num = -1;
  bus.quadhd_io_num = -1;
  bus.max_transfer_sz = 4000;
  gpio_set_pull_mode(pins::SD_MISO, GPIO_PULLUP_ONLY);
  esp_err_t e = spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_CH_AUTO);
  if (e != ESP_OK) { result(name, false, esp_err_to_name(e)); return; }

  sdmmc_host_t host = SDSPI_HOST_DEFAULT();
  host.slot = SPI2_HOST;
  sdspi_device_config_t slot = SDSPI_DEVICE_CONFIG_DEFAULT();
  slot.gpio_cs = pins::SD_CS;
  slot.host_id = SPI2_HOST;
  esp_vfs_fat_mount_config_t mc = VFS_FAT_MOUNT_DEFAULT_CONFIG();
  mc.format_if_mount_failed = false;
  mc.max_files = 4;
  sdmmc_card_t *card = nullptr;
  e = esp_vfs_fat_sdspi_mount("/sd", &host, &slot, &mc, &card);
  if (e != ESP_OK) {
    CONSOLE.printf("sd: mount failed: %s (ESP_FAIL = no FAT filesystem; a timeout = wiring, power or no card)\n",
                   esp_err_to_name(e));
    spi_bus_free(SPI2_HOST);
    pins::idle();
    result(name, false, "mount failed");
    return;
  }
  sdmmc_card_print_info(stdout, card);
  fflush(stdout);
  uint64_t total = 0, freeB = 0;
  if (esp_vfs_fat_info("/sd", &total, &freeB) == ESP_OK)
    CONSOLE.printf("sd: FAT volume %.2f GB, %.2f GB free\n", total / 1e9, freeB / 1e9);

  const char *path = "/sd/hwtest.txt";
  char want[96], got[96] = {};
  snprintf(want, sizeof want, "Retro Amiga Drive firmware %s\n", esp_app_get_description()->version);
  const char *why = "ok";
  bool pass = false;
  if (FILE *f = fopen(path, "w")) {
    const bool wrote = fputs(want, f) >= 0;
    if (fclose(f) != 0 || !wrote) why = "write failed";
  } else {
    why = "cannot create the file";
  }
  if (!strcmp(why, "ok")) {
    CONSOLE.printf("sd: wrote %s: %s", path, want);
    if (FILE *f = fopen(path, "r")) {
      const size_t n = fread(got, 1, sizeof got - 1, f);
      got[n] = 0;
      fclose(f);
      CONSOLE.printf("sd: read back %u bytes: %s", (unsigned)n, got);
      if (strcmp(got, want) != 0) why = "read-back differs";
    } else {
      why = "cannot reopen the file";
    }
    struct stat st;
    if (unlink(path) != 0) {
      if (!strcmp(why, "ok")) why = "delete failed";
    } else if (stat(path, &st) == 0) {
      if (!strcmp(why, "ok")) why = "file still there after delete";
    } else {
      CONSOLE.println("sd: deleted; the file is gone");
    }
    pass = !strcmp(why, "ok");
  }
  esp_vfs_fat_sdcard_unmount("/sd", card);
  spi_bus_free(SPI2_HOST);
  pins::idle();
  result(name, pass, pass ? "card mounted, write / read-back / delete ok" : why);
}

// ------------------------------------------------------------------ RFID (RC522, SPI3)
// Register-level, from the NXP MFRC522 datasheet and ISO/IEC 14443-3. Reads UIDs only.
enum : uint8_t {
  CommandReg = 0x01, ComIrqReg = 0x04, ErrorReg = 0x06, FIFODataReg = 0x09, FIFOLevelReg = 0x0A,
  ControlReg = 0x0C, BitFramingReg = 0x0D, CollReg = 0x0E, ModeReg = 0x11, TxControlReg = 0x14,
  TxASKReg = 0x15, TModeReg = 0x2A, TPrescalerReg = 0x2B, TReloadRegH = 0x2C, TReloadRegL = 0x2D,
  VersionReg = 0x37,
};
enum : uint8_t { CmdIdle = 0x00, CmdTransceive = 0x0C, CmdSoftReset = 0x0F };

spi_device_handle_t rc;

void wr(uint8_t reg, uint8_t v) {
  spi_transaction_t t = {};
  t.flags = SPI_TRANS_USE_TXDATA;
  t.length = 16;
  t.tx_data[0] = (uint8_t)((reg << 1) & 0x7E);
  t.tx_data[1] = v;
  spi_device_polling_transmit(rc, &t);
}
uint8_t rd(uint8_t reg) {
  spi_transaction_t t = {};
  t.flags = SPI_TRANS_USE_TXDATA | SPI_TRANS_USE_RXDATA;
  t.length = 16;
  t.tx_data[0] = (uint8_t)(0x80 | ((reg << 1) & 0x7E));
  spi_device_polling_transmit(rc, &t);
  return t.rx_data[1];
}
void setBits(uint8_t reg, uint8_t m) { wr(reg, rd(reg) | m); }
void clrBits(uint8_t reg, uint8_t m) { wr(reg, rd(reg) & ~m); }

// ISO/IEC 14443-3 Annex B CRC_A, appended low byte first.
void crcA(uint8_t *d, size_t n) {
  uint16_t crc = 0x6363;
  for (size_t i = 0; i < n; i++) {
    uint8_t ch = d[i] ^ (uint8_t)crc;
    ch ^= (uint8_t)(ch << 4);
    crc = (uint16_t)((crc >> 8) ^ ((uint16_t)ch << 8) ^ ((uint16_t)ch << 3) ^ (ch >> 4));
  }
  d[n] = (uint8_t)crc;
  d[n + 1] = (uint8_t)(crc >> 8);
}

// Sends `n` bytes (the last with `txBits` valid bits, 0 = 8) and returns the number of bytes
// received into `out`, or -1 on timeout or error.
int transceive(const uint8_t *in, size_t n, uint8_t txBits, uint8_t *out, size_t outMax) {
  wr(CommandReg, CmdIdle);
  wr(ComIrqReg, 0x7F);     // clear the interrupt flags
  wr(FIFOLevelReg, 0x80);  // flush the FIFO
  for (size_t i = 0; i < n; i++) wr(FIFODataReg, in[i]);
  wr(BitFramingReg, txBits & 0x07);
  wr(CommandReg, CmdTransceive);
  setBits(BitFramingReg, 0x80);  // StartSend
  const uint32_t t0 = millis();
  uint8_t irq = 0;
  for (;;) {
    irq = rd(ComIrqReg);
    if (irq & 0x30) break;                           // RxIRq or IdleIRq
    if ((irq & 0x01) || millis() - t0 > 40) break;  // TimerIRq (25 ms) or a safety stop
  }
  clrBits(BitFramingReg, 0x80);
  if (!(irq & 0x30)) return -1;
  if (rd(ErrorReg) & 0x1B) return -1;  // BufferOvfl, CollErr, ParityErr, ProtocolErr
  size_t got = rd(FIFOLevelReg);
  if (got > outMax) got = outMax;
  for (size_t i = 0; i < got; i++) out[i] = rd(FIFODataReg);
  return (int)got;
}

struct Uid {
  uint8_t b[10];
  uint8_t len = 0;
  uint8_t sak = 0;
  bool operator==(const Uid &o) const { return len == o.len && !memcmp(b, o.b, len); }
};

// REQA, then anticollision + SELECT for each cascade level, then HLTA (so the card stays quiet
// to REQA until it leaves the field). Returns false if no card answered.
bool readUid(Uid &u) {
  uint8_t buf[12];
  clrBits(CollReg, 0x80);  // ValuesAfterColl = 0
  buf[0] = 0x26;           // REQA, 7 bits
  if (transceive(buf, 1, 7, buf, sizeof buf) != 2) return false;
  u.len = 0;
  static const uint8_t SEL[3] = {0x93, 0x95, 0x97};
  for (int level = 0; level < 3; level++) {
    uint8_t ac[2] = {SEL[level], 0x20}, r[5];
    if (transceive(ac, 2, 0, r, sizeof r) != 5) return false;
    if ((r[0] ^ r[1] ^ r[2] ^ r[3]) != r[4]) return false;  // BCC
    uint8_t sel[9] = {SEL[level], 0x70, r[0], r[1], r[2], r[3], r[4]};
    crcA(sel, 7);
    uint8_t sak[3];
    if (transceive(sel, 9, 0, sak, sizeof sak) != 3) return false;
    u.sak = sak[0];
    if (sak[0] & 0x04) {  // UID not complete: r[0] is the cascade tag 0x88
      memcpy(u.b + u.len, r + 1, 3);
      u.len += 3;
    } else {
      memcpy(u.b + u.len, r, 4);
      u.len += 4;
      uint8_t hlta[4] = {0x50, 0x00};
      crcA(hlta, 2);
      transceive(hlta, 4, 0, buf, sizeof buf);  // no answer expected
      return true;
    }
  }
  return false;
}

std::string uidText(const Uid &u) {
  std::string s;
  char h[4];
  for (int i = 0; i < u.len; i++) {
    snprintf(h, sizeof h, i ? ":%02X" : "%02X", u.b[i]);
    s += h;
  }
  return s;
}

// Waits up to `ms` for a card whose UID isn't `not` (pass len 0 for any card).
bool waitCard(Uid &u, const Uid &notThis, uint32_t ms) {
  const uint32_t t0 = millis();
  while (millis() - t0 < ms) {
    Uid c;
    if (readUid(c) && !(c == notThis)) {
      u = c;
      return true;
    }
    delay(50);
  }
  return false;
}

void testRfid(uint32_t seconds) {
  const char *name = "rfid";
  gpio_set_level(pins::RFID_RST, 1);  // out of hard power-down
  delay(50);
  spi_bus_config_t bus = {};
  bus.mosi_io_num = pins::RFID_MOSI;
  bus.miso_io_num = pins::RFID_MISO;
  bus.sclk_io_num = pins::RFID_SCK;
  bus.quadwp_io_num = -1;
  bus.quadhd_io_num = -1;
  esp_err_t e = spi_bus_initialize(SPI3_HOST, &bus, SPI_DMA_DISABLED);
  if (e != ESP_OK) { pins::idle(); result(name, false, esp_err_to_name(e)); return; }
  spi_device_interface_config_t dc = {};
  dc.mode = 0;
  dc.clock_speed_hz = 4 * 1000 * 1000;
  dc.spics_io_num = pins::RFID_SS;
  dc.queue_size = 1;
  spi_bus_add_device(SPI3_HOST, &dc, &rc);

  auto finish = [&](bool pass, const char *why) {
    clrBits(TxControlReg, 0x03);  // antenna off
    spi_bus_remove_device(rc);
    spi_bus_free(SPI3_HOST);
    pins::idle();  // RST low again
    result(name, pass, why);
  };

  wr(CommandReg, CmdSoftReset);
  delay(50);
  const uint8_t ver = rd(VersionReg);
  const char *chip = ver == 0x91 ? "MFRC522 v1.0" : ver == 0x92 ? "MFRC522 v2.0" : ver == 0x88 ? "FM17522 clone"
                   : ver == 0x12 ? "counterfeit MFRC522" : "unknown";
  CONSOLE.printf("rfid: VersionReg = 0x%02X (%s)\n", ver, chip);
  if (ver == 0x00 || ver == 0xFF) { finish(false, "no answer on SPI (wiring or power)"); return; }

  wr(TModeReg, 0x80);       // timer starts at the end of each transmission
  wr(TPrescalerReg, 0xA9);  // 13.56 MHz / (2*169+1) = 40 kHz: 25 us per tick
  wr(TReloadRegH, 0x03);    // 1000 ticks = 25 ms timeout
  wr(TReloadRegL, 0xE8);
  wr(TxASKReg, 0x40);  // 100 % ASK
  wr(ModeReg, 0x3D);   // CRC preset 0x6363
  setBits(TxControlReg, 0x03);  // antenna on

  const uint32_t ms = seconds * 1000;
  Uid none, a, b;
  CONSOLE.printf(">>> Present card 1 (waiting up to %lu s)\n", (unsigned long)seconds);
  if (!waitCard(a, none, ms)) { finish(false, "no card 1"); return; }
  CONSOLE.printf("rfid: card 1 UID %s (%u bytes, SAK 0x%02X)\n", uidText(a).c_str(), a.len, a.sak);
  chirp();
  CONSOLE.printf(">>> Remove card 1 and present card 2 (waiting up to %lu s)\n", (unsigned long)seconds);
  if (!waitCard(b, a, ms)) { finish(false, "no second, different card"); return; }
  CONSOLE.printf("rfid: card 2 UID %s (%u bytes, SAK 0x%02X)\n", uidText(b).c_str(), b.len, b.sak);
  chirp();
  finish(true, "two cards read, UIDs differ");
}

}  // namespace

namespace {
bool cmdHw(const console::Args &a, console::Out &) {
  if (a.size() < 2) return false;
  run(a[1], a[2], a[3]);
  return true;
}
}  // namespace

void run(const std::string &what, const std::string &arg, const std::string &arg2) {
  if (what == "sd") testSd();
  else if (what == "sdbench") benchSd(arg.empty() ? SDMMC_FREQ_DEFAULT : atoi(arg.c_str()), arg2 == "force");
  else if (what == "rfid") testRfid(arg.empty() ? 60 : (uint32_t)atoi(arg.c_str()));
  else if (what == "beep") testBeep();
  else CONSOLE.println("hw sd | hw sdbench [kHz [force]] | hw rfid [seconds] | hw beep");
}

void begin() {
  console::add({"hw", "sd|sdbench [kHz [force]]|rfid [s]|beep",
                "bring-up tests (temporary): SD card, SD timing (default 20000 kHz), RFID reader (two cards), amplifier",
                "Hardware bring-up tests.", "diagnostics", console::SLOW, cmdHw});
}

}  // namespace hwtest
