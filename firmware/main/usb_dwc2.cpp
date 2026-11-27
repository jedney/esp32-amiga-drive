// usb_dwc2.cpp - see usb_dwc2.h.
//
// Register layout, endpoint handling and the init sequence follow the Greaseweazle firmware's
// src/usb/hw_dwc_otg.{c,h} and hw_f7.c (Full Speed path), written and released into the public
// domain (Unlicense) by Keir Fraser. Differences for this port:
//   - the ESP32-S3's PHY and clocks are brought up by ESP-IDF's usb_new_phy(); the STM32-only
//     GCCFG register is not touched;
//   - process() handles one kind of event per call, so a caller can stop between events;
//   - FIFO RAM is sized from GHWCFG3;
//   - abortTx() frees an IN endpoint whose data the host never collected;
//   - unexpected states are handled defensively instead of with ASSERT.
#include "usb_dwc2.h"

#include <stdio.h>
#include <string.h>

#include "esp_attr.h"
#include "esp_intr_alloc.h"
#include "esp_timer.h"
#include "esp_private/usb_phy.h"
#include "esp_rom_sys.h"
#include "soc/interrupts.h"
#include "soc/rtc_cntl_reg.h"

namespace usbdwc2 {

namespace {

// ------------------------------------------------------------------ registers (hw_dwc_otg.h)

struct Otg {
  uint32_t gotgctl, gotgint, gahbcfg, gusbcfg, grstctl, gintsts, gintmsk, grxstsr, grxstsp,
      grxfsiz, dieptxf0, hnptxsts, _0[2], gccfg, cid, _1[48], hptxfsiz, dieptxf[15];
};
struct OtgD {
  uint32_t dcfg, dctl, dsts, _7, diepmsk, doepmsk, daint, daintmsk, _8[2], dvbusdis, dvbuspulse,
      _9, diepempmsk;
};
struct OtgDiep {
  uint32_t ctl, _0, intsts, _1, tsiz, dma, txfsts, _3;
};
struct OtgDoep {
  uint32_t ctl, _0, intsts, _1, tsiz, dma, _2[2];
};

constexpr uintptr_t OTG_BASE = 0x60080000;  // USB_DWC (esp32s3.peripherals.ld)
volatile Otg *const otg = (volatile Otg *)(OTG_BASE + 0x000);
volatile OtgD *const otgd = (volatile OtgD *)(OTG_BASE + 0x800);
volatile OtgDiep *const otg_diep = (volatile OtgDiep *)(OTG_BASE + 0x900);
volatile OtgDoep *const otg_doep = (volatile OtgDoep *)(OTG_BASE + 0xb00);
volatile uint32_t *const otg_pcgcctl = (volatile uint32_t *)(OTG_BASE + 0xe00);
inline volatile uint32_t *dfifo(int ep) { return (volatile uint32_t *)(OTG_BASE + 0x1000 * (ep + 1)); }

constexpr uint32_t GOTGCTL_BVALOVAL = 1u << 7, GOTGCTL_BVALOEN = 1u << 6;
constexpr uint32_t GAHBCFG_GINTMSK = 1u << 0;
constexpr uint32_t GUSBCFG_FDMOD = 1u << 30, GUSBCFG_PHYSEL = 1u << 6;
constexpr uint32_t GUSBCFG_TRDT_MASK = 0xfu << 10;
constexpr uint32_t GUSBCFG_TRDT(uint32_t x) { return x << 10; }
constexpr uint32_t GRSTCTL_AHBIDL = 1u << 31, GRSTCTL_TXFFLSH = 1u << 5,
                   GRSTCTL_RXFFLSH = 1u << 4, GRSTCTL_CSRST = 1u << 0;
constexpr uint32_t GRSTCTL_TXFNUM(uint32_t x) { return x << 6; }
constexpr uint32_t GINT_OEPINT = 1u << 19, GINT_IEPINT = 1u << 18, GINT_ENUMDNE = 1u << 13,
                   GINT_USBRST = 1u << 12, GINT_RXFLVL = 1u << 4;
constexpr uint32_t STS_DATA_UPDT = 2, STS_SETUP_UPDT = 6;
constexpr uint32_t DCFG_DAD(uint32_t x) { return x << 4; }
constexpr uint32_t DSPD_FULL = 3;
constexpr uint32_t DCTL_CGINAK = 1u << 8, DCTL_SDIS = 1u << 1, DCTL_RWUSIG = 1u << 0;
constexpr uint32_t DIEPMSK_TOM = 1u << 3, DIEPMSK_EPDM = 1u << 1, DIEPMSK_XFRCM = 1u << 0;
constexpr uint32_t DIEPINT_INEPNE = 1u << 6, DIEPINT_EPDISD = 1u << 1, DIEPINT_XFRC = 1u << 0;
constexpr uint32_t DOEPMSK_NAKM = 1u << 13, DOEPMSK_STSPHSRXM = 1u << 5, DOEPMSK_STUPM = 1u << 3,
                   DOEPMSK_EPDM = 1u << 1, DOEPMSK_XFRCM = 1u << 0;
constexpr uint32_t DEPCTL_EPENA = 1u << 31, DEPCTL_EPDIS = 1u << 30, DEPCTL_SD0PID = 1u << 28,
                   DEPCTL_SNAK = 1u << 27, DEPCTL_CNAK = 1u << 26, DEPCTL_STALL = 1u << 21,
                   DEPCTL_USBAEP = 1u << 15;
constexpr uint32_t DEPCTL_TXFNUM(uint32_t x) { return x << 22; }
constexpr uint32_t DEPCTL_EPTYP(uint32_t x) { return x << 18; }
constexpr uint32_t DEPCTL_MPSIZ(uint32_t x) { return x << 0; }
constexpr uint32_t DOEPTSZ_STUPCNT = 3u << 29;
constexpr uint32_t TSIZ_PKTCNT(uint32_t x) { return x << 19; }

// ---------------------------------------------------------------------------- driver state

constexpr int NR_EP = 4;           // EP0, notification IN 1, bulk OUT 2, bulk IN 3
constexpr uint32_t MPS = 64;       // Full Speed
// Full-64 compatibility/diagnostic mode only: gaps reduced Windows cancellation loss (#1),
// but failed stalled-reader tests. The default 63-byte short packets need no such gaps.
constexpr uint32_t BULK_READ_BYTES = 4096, BULK_READ_GAP_MS = 2;
// Retained to compare the rejected timing mitigations with short-packet mode.
int32_t paceUs = 1250;
uint32_t paceCount = 0, paceMin = UINT32_MAX, paceMax = 0;
uint64_t paceTotal = 0;
uint32_t packetLimit = 1;
uint32_t packetBytes = 63;  // default; saved usb.packet is applied by the USB task before connect
uint32_t txBoundaryCrossings = 0;
// FIFO RAM: the size is read from GHWCFG3 (200 words, 800 bytes, on the ESP32-S3; not the 256
// that some ports assume: going past the end wedges the endpoint). RX gets 56 words (two packets
// plus status entries), EP0-2 16 words each, and the bulk IN endpoint the rest, in whole packets
// (96 words, 6 packets, on the ESP32-S3; see txMax).
constexpr uint32_t RX_WORDS = 56, SMALL_TX_WORDS = 16;
uint32_t txWords[NR_EP] = {SMALL_TX_WORDS, SMALL_TX_WORDS, SMALL_TX_WORDS, 0};

struct RxBuf {
  uint32_t data[MPS / 4];
  uint32_t count;
};
RxBuf rx_buf0[1], rx_bufn[32];

struct Ep {
  RxBuf *rx;
  uint16_t rxc, rxp, rx_nr;
  bool rx_active, tx_ready;
} eps[NR_EP];
uint32_t bulkBurst = 0;
uint32_t txStreamOffset = 0;

inline RxBuf &rxAt(Ep &ep, uint16_t idx) { return ep.rx[idx & (ep.rx_nr - 1)]; }

TaskHandle_t notifyTask = nullptr;
intr_handle_t intrHandle = nullptr;
usb_phy_handle_t phy = nullptr;

// Busy-wait for a register condition, at most `us` microseconds.
template <class F> bool waitFor(F cond, uint32_t us) {
  for (uint32_t i = 0; i < us; i++) {
    if (cond()) return true;
    esp_rom_delay_us(1);
  }
  return cond();
}

void core_reset() {
  waitFor([] { return (otg->grstctl & GRSTCTL_AHBIDL) != 0; }, 100000);
  otg->grstctl |= GRSTCTL_CSRST;
  waitFor([] { return (otg->grstctl & GRSTCTL_CSRST) == 0; }, 100000);
}

void flush_tx_fifo(uint32_t num) {
  otg->grstctl = GRSTCTL_TXFFLSH | GRSTCTL_TXFNUM(num);
  waitFor([] { return (otg->grstctl & GRSTCTL_TXFFLSH) == 0; }, 10000);
}

void flush_rx_fifo() {
  otg->grstctl = GRSTCTL_RXFFLSH;
  waitFor([] { return (otg->grstctl & GRSTCTL_RXFFLSH) == 0; }, 10000);
}

void ep0_out_start() { otg_doep[0].tsiz = DOEPTSZ_STUPCNT | TSIZ_PKTCNT(1) | (3 * 8); }

void prepare_rx(uint8_t epnr) {
  Ep &ep = eps[epnr];
  volatile OtgDoep &doep = otg_doep[epnr];
  if (ep.rx_active || !ep.rx) return;
  uint16_t nr = ep.rx_nr - (uint16_t)(ep.rxp - ep.rxc);  // free slots
  if (nr <= ep.rx_nr / 2) return;
  const uint32_t mps = epnr == 0 ? MPS : (doep.ctl & 0x7ff);
  uint32_t tsiz = doep.tsiz & 0xe0000000;
  tsiz |= TSIZ_PKTCNT(nr);
  tsiz |= mps * nr;
  doep.tsiz = tsiz;
  doep.ctl |= DEPCTL_CNAK | DEPCTL_EPENA;
  ep.rx_active = true;
}

// FIFO access must not be interleaved with any other access to the controller (DWC2 programming
// guide: a packet is written to a TX FIFO, or popped from the RX FIFO, in one go). Only this
// task touches the controller, and this lock keeps the interrupt handler out while it does.
portMUX_TYPE fifoMux = portMUX_INITIALIZER_UNLOCKED;

// The FIFO code runs from IRAM, so a packet goes in or out in one short, fixed burst: from
// flash it could stall part-way on an instruction-cache miss (the two cores share the cache, and
// Wi-Fi code on core 1 evicts it). Retained hardening from the packet-loss investigation;
// the captured Windows cancellation was resolved by short payloads, not this IRAM change.
// See docs/usb-packet-loss.md for the diagnosis, evidence and saved compatibility override.
IRAM_ATTR void read_packet(uint32_t *p, uint32_t len) {
  volatile uint32_t *fifo = dfifo(0);
  for (uint32_t n = (len + 3) / 4; n--;) {
    const uint32_t w = *fifo;
    if (p) *p++ = w;
  }
}

// Starts an IN transfer: transfer size, enable (as Greaseweazle: NAK cleared), then the data
// into the FIFO, all in one uninterrupted burst, so the endpoint is never enabled for longer
// than the fill itself takes (about a microsecond per packet).
IRAM_ATTR void start_in(volatile OtgDiep &diep, uint32_t tsiz, const void *buf, uint8_t epnr, uint32_t len) {
  const uint8_t *p = (const uint8_t *)buf;
  volatile uint32_t *fifo = dfifo(epnr);
  portENTER_CRITICAL(&fifoMux);
  diep.tsiz = tsiz;
  diep.ctl |= DEPCTL_CNAK | DEPCTL_EPENA;
  for (uint32_t i = 0; i < len; i += 4) {
    uint32_t w = 0;
    const uint32_t k = len - i < 4 ? len - i : 4;  // no assumption about alignment
    for (uint32_t j = 0; j < k; j++) w |= (uint32_t)p[i + j] << (8 * j);
    *fifo = w;
  }
  portEXIT_CRITICAL(&fifoMux);
}

void fifos_init() {
  const uint32_t depth = otg->_1[3] >> 16;  // GHWCFG3.DFIFODEPTH, in words
  const uint32_t rest = depth - RX_WORDS - 3 * SMALL_TX_WORDS;
  txWords[3] = rest - rest % (MPS / 4);
  otg->grxfsiz = RX_WORDS;
  uint32_t base = RX_WORDS;
  otg->dieptxf0 = (txWords[0] << 16) | base;
  for (int i = 1; i < NR_EP; i++) {
    base += txWords[i - 1];
    otg->dieptxf[i - 1] = (txWords[i] << 16) | base;
  }
}

void handle_reset(gwusb::Core &core) {
  otgd->dctl &= ~DCTL_RWUSIG;
  flush_tx_fifo(0x10);
  for (int i = 0; i < NR_EP; i++) {
    otg_diep[i].ctl &= ~(DEPCTL_STALL | DEPCTL_USBAEP | DEPCTL_MPSIZ(0x7ff) |
                         DEPCTL_TXFNUM(0xf) | DEPCTL_SD0PID | DEPCTL_EPTYP(3));
    otg_doep[i].ctl &= ~(DEPCTL_STALL | DEPCTL_USBAEP | DEPCTL_MPSIZ(0x7ff) | DEPCTL_SD0PID |
                         DEPCTL_EPTYP(3));
  }
  otgd->daintmsk = 0x10001u;
  otgd->doepmsk |= DOEPMSK_STUPM | DOEPMSK_XFRCM | DOEPMSK_EPDM | DOEPMSK_STSPHSRXM |
                   DOEPMSK_NAKM;
  otgd->diepmsk |= DIEPMSK_TOM | DIEPMSK_XFRCM | DIEPMSK_EPDM;
  otgd->dcfg &= ~DCFG_DAD(0x7f);  // address 0
  ep0_out_start();
  memset(eps, 0, sizeof eps);
  bulkBurst = 0;
  txStreamOffset = 0;
  core.busReset();
}

void handle_rx_transfer() {
  portENTER_CRITICAL(&fifoMux);  // the status pop and its data are one FIFO access
  const uint32_t grxsts = otg->grxstsp;
  uint32_t bcnt = (grxsts >> 4) & 0x7ff;
  const uint32_t epnr = grxsts & 0xf;
  const uint32_t sts = (grxsts >> 17) & 0xf;
  if (sts != STS_SETUP_UPDT && sts != STS_DATA_UPDT) {
    portEXIT_CRITICAL(&fifoMux);
    return;
  }
  if (sts == STS_SETUP_UPDT) bcnt = 8;
  if (epnr >= NR_EP || !eps[epnr].rx || (uint16_t)(eps[epnr].rxp - eps[epnr].rxc) >= eps[epnr].rx_nr ||
      bcnt > MPS) {
    read_packet(nullptr, bcnt);  // nowhere to put it: drop it (should not happen)
    portEXIT_CRITICAL(&fifoMux);
    return;
  }
  Ep &ep = eps[epnr];
  RxBuf &b = rxAt(ep, ep.rxp++);
  read_packet(b.data, bcnt);
  b.count = bcnt;
  portEXIT_CRITICAL(&fifoMux);
}

void handle_oepint(gwusb::Core &core, uint8_t epnr) {
  const uint32_t oepint = otg_doep[epnr].intsts & otgd->doepmsk;
  Ep &ep = eps[epnr];
  otg_doep[epnr].intsts = oepint;
  if (oepint & DOEPMSK_XFRCM) {
    ep.rx_active = false;
    if (epnr == 0) core.ep0Rx(false);
  }
  if (oepint & DOEPMSK_STUPM) {
    ep.rx_active = false;
    if (epnr == 0) core.ep0Rx(true);
  }
  prepare_rx(epnr);
}

uint32_t ep3Seen = 0;  // diagnostics: every DIEPINT flag seen on the bulk IN endpoint

// The bulk IN packet in flight, kept so that a packet the controller has lost can be reloaded.
constexpr uint32_t DIEPINT_NAK = 1u << 13, DIEPINT_ITTXFE = 1u << 4;
constexpr int64_t TX_WEDGE_US = 20000;
struct {
  uint32_t data[512 / 4];  // the whole transfer (up to the bulk IN FIFO, 384 bytes)
  uint32_t len;
  int64_t at;
  uint32_t pid, offset;
} txw;
uint32_t txRecoveries = 0, txLeftovers = 0;
uint32_t clearHaltsIn = 0, clearHaltsOut = 0;  // diagnostics: pipe resets by the host
uint32_t txDone = 0, txPidErrors = 0, txEarlyDone = 0, txDuplicateDone = 0;
uint32_t firstTxAnomaly = UINT32_MAX;

void handle_iepint(gwusb::Core &core, uint8_t epnr) {
  if (epnr == 3) ep3Seen |= otg_diep[3].intsts;
  const uint32_t iepint = otg_diep[epnr].intsts & otgd->diepmsk;
  otg_diep[epnr].intsts = iepint;
  if (iepint & DIEPINT_XFRC) {
    if (epnr == gwusb::EP_TX) {
      const uint32_t ctl = otg_diep[epnr].ctl, tsiz = otg_diep[epnr].tsiz;
      const uint32_t pkts = txw.len ? (txw.len + MPS - 1) / MPS : 1;
      const bool pidError = ((ctl >> 16) & 1) != (txw.pid ^ (pkts & 1));
      const bool early = (ctl & DEPCTL_EPENA) || ((tsiz >> 19) & 0x3ff);
      const bool duplicate = eps[epnr].tx_ready;
      txDone++;
      txPidErrors += pidError;
      txEarlyDone += early;
      txDuplicateDone += duplicate;
      if ((pidError || early || duplicate) && firstTxAnomaly == UINT32_MAX)
        firstTxAnomaly = txw.offset;
    }
    eps[epnr].tx_ready = true;
    if (epnr == 0) core.ep0TxDone();
  }
}

// Not in IRAM: the task it wakes runs from flash too, so nothing is gained while the flash
// cache is off.
void isr(void *) {
  // Wake the polling task; stay masked (at the CPU's interrupt controller, so the USB controller
  // itself is never touched here) until the task has dealt with the controller.
  esp_intr_disable(intrHandle);
  BaseType_t woken = pdFALSE;
  if (notifyTask) vTaskNotifyGiveFromISR(notifyTask, &woken);
  portYIELD_FROM_ISR(woken);
}

}  // namespace

// ------------------------------------------------------------------------------- interface

bool Dwc2::begin(TaskHandle_t notify) {
  notifyTask = notify;

  // Before starting the OTG controller (as Arduino-ESP32 does): let the USB peripheral and its
  // pads be reset, in case the ROM left them in a persistent (download) state.
  REG_CLR_BIT(RTC_CNTL_USB_CONF_REG, RTC_CNTL_IO_MUX_RESET_DISABLE);
  REG_CLR_BIT(RTC_CNTL_USB_CONF_REG, RTC_CNTL_USB_RESET_DISABLE);

  usb_phy_config_t pc = {};
  pc.controller = USB_PHY_CTRL_OTG;
  pc.target = USB_PHY_TARGET_INT;
  pc.otg_mode = USB_OTG_MODE_DEVICE;
  pc.otg_speed = USB_PHY_SPEED_FULL;
  if (usb_new_phy(&pc, &phy) != ESP_OK) return false;

  // USB_CoreInit (hw_f7.c, Full Speed): the FS serial transceiver, then a core reset.
  otg->gusbcfg |= GUSBCFG_PHYSEL;
  core_reset();

  // dwc_otg_init(): force device mode (25 ms to take effect).
  otg->gusbcfg |= GUSBCFG_FDMOD;
  vTaskDelay(pdMS_TO_TICKS(25));
  for (int i = 0; i < 15; i++) otg->dieptxf[i] = 0;
  otg->gotgctl |= GOTGCTL_BVALOVAL | GOTGCTL_BVALOEN;  // VBUS (B-session) valid
  *otg_pcgcctl = 0;                                     // restart the PHY clock
  otgd->dcfg = DSPD_FULL;
  flush_tx_fifo(0x10);
  flush_rx_fifo();
  otgd->diepmsk = 0;
  otgd->doepmsk = 0;
  otgd->daintmsk = 0;
  for (int i = 0; i < NR_EP; i++) {
    const bool ena = otg_diep[i].ctl & DEPCTL_EPENA;
    otg_diep[i].ctl = !ena ? 0 : i == 0 ? DEPCTL_SNAK : DEPCTL_SNAK | DEPCTL_EPDIS;
    otg_diep[i].tsiz = 0;
    otg_diep[i].intsts = 0xffff;
  }
  for (int i = 0; i < NR_EP; i++) {
    const bool ena = otg_doep[i].ctl & DEPCTL_EPENA;
    otg_doep[i].ctl = !ena ? 0 : i == 0 ? DEPCTL_SNAK : DEPCTL_SNAK | DEPCTL_EPDIS;
    otg_doep[i].tsiz = 0;
    otg_doep[i].intsts = 0xffff;
  }
  otg->gintsts = ~0u;
  otg->gintmsk = GINT_USBRST | GINT_ENUMDNE | GINT_IEPINT | GINT_OEPINT | GINT_RXFLVL;
  fifos_init();
  // Turnaround time for Full Speed on this chip (as ESP-IDF's TinyUSB port sets it).
  otg->gusbcfg = (otg->gusbcfg & ~GUSBCFG_TRDT_MASK) | GUSBCFG_TRDT(5);

  if (esp_intr_alloc(ETS_USB_INTR_SOURCE, ESP_INTR_FLAG_LOWMED, isr, nullptr,
                     &intrHandle) != ESP_OK)
    return false;

  otg->gahbcfg |= GAHBCFG_GINTMSK;  // the controller's interrupt output stays on
  otgd->dctl &= ~DCTL_SDIS;          // connect
  vTaskDelay(pdMS_TO_TICKS(3));
  enableInterrupt();
  return true;
}

void Dwc2::enableInterrupt() { esp_intr_enable(intrHandle); }

void Dwc2::setPacingUs(int32_t us) {
  paceUs = us < PACE_LEGACY ? PACE_LEGACY : us > 2000 ? 2000 : us;
  bulkBurst = 0;
  paceCount = paceMax = 0;
  paceMin = UINT32_MAX;
  paceTotal = 0;
  txDone = txPidErrors = txEarlyDone = txDuplicateDone = 0;
  firstTxAnomaly = UINT32_MAX;
  txBoundaryCrossings = 0;
}

void Dwc2::setPacketLimit(uint32_t packets) { packetLimit = packets < 1 ? 1 : packets > 6 ? 6 : packets; }

void Dwc2::setPacketBytes(uint32_t bytes) {
  packetBytes = bytes == 63 ? 63 : 64;
  bulkBurst = txStreamOffset = 0;
}

void Dwc2::describe(char *out, size_t n) {
  const Ep &rx = eps[gwusb::EP_RX];
  const uint32_t dsts = otgd->dsts;
  snprintf(out, n,
           "dsts=%08lx (frame %lu) dctl=%08lx\n"
           "  gintsts=%08lx gintmsk=%08lx gahbcfg=%08lx daint=%08lx\n"
           "  ep3 in: ready=%d ctl=%08lx tsiz=%08lx int=%08lx txfsts=%lu words; reloaded %lu, leftovers %lu\n"
           "  ep2 out: queued=%u active=%d ctl=%08lx tsiz=%08lx\n"
           "  ep3 flags seen: %08lx  ghwcfg3=%08lx (FIFO RAM %lu words)\n"
           "  CLEAR_FEATURE(ENDPOINT_HALT) from the host: IN %lu, OUT %lu (a host resets a pipe after "
           "transfer errors)\n"
           "  IN completions %lu: PID errors %lu, early %lu, duplicate %lu, first anomaly offset %lu\n"
           "  pacing %ld (-1=two ticks 0..2000=us): %lu gaps, actual min/mean/max %lu/%llu/%lu us\n"
           "  bulk IN payload limit %lu bytes (descriptor MPS 64), transfer limit %lu packets; unguarded boundary crossings %lu",
           (unsigned long)dsts, (unsigned long)((dsts >> 8) & 0x3fff),
           (unsigned long)otgd->dctl,
           (unsigned long)otg->gintsts, (unsigned long)otg->gintmsk, (unsigned long)otg->gahbcfg,
           (unsigned long)otgd->daint, (int)eps[gwusb::EP_TX].tx_ready,
           (unsigned long)otg_diep[3].ctl, (unsigned long)otg_diep[3].tsiz,
           (unsigned long)otg_diep[3].intsts, (unsigned long)(otg_diep[3].txfsts & 0xffff),
           (unsigned long)txRecoveries, (unsigned long)txLeftovers,
           (unsigned)(uint16_t)(rx.rxp - rx.rxc), (int)rx.rx_active, (unsigned long)otg_doep[2].ctl,
           (unsigned long)otg_doep[2].tsiz, (unsigned long)ep3Seen, (unsigned long)otg->_1[3],
           (unsigned long)(otg->_1[3] >> 16), (unsigned long)clearHaltsIn, (unsigned long)clearHaltsOut,
           (unsigned long)txDone, (unsigned long)txPidErrors, (unsigned long)txEarlyDone,
           (unsigned long)txDuplicateDone, (unsigned long)firstTxAnomaly,
           (long)paceUs, (unsigned long)paceCount,
           (unsigned long)(paceCount ? paceMin : 0),
           (unsigned long long)(paceCount ? paceTotal / paceCount : 0), (unsigned long)paceMax,
           (unsigned long)packetBytes, (unsigned long)packetLimit, (unsigned long)txBoundaryCrossings);
}

bool Dwc2::process(gwusb::Core &core) {
  const uint32_t gintsts = otg->gintsts & otg->gintmsk;

  if (gintsts & GINT_OEPINT) {
    uint32_t mask = ((otgd->daint & otgd->daintmsk) >> 16) & 0xffff;
    for (uint8_t ep = 0; mask; mask >>= 1, ep++)
      if (mask & 1) handle_oepint(core, ep);
    return true;
  }
  if (gintsts & GINT_IEPINT) {
    uint32_t mask = otgd->daint & otgd->daintmsk & 0xffff;
    for (uint8_t ep = 0; mask; mask >>= 1, ep++)
      if (mask & 1) handle_iepint(core, ep);
    return true;
  }
  if (gintsts & GINT_ENUMDNE) {
    // USB_ActivateSetup
    otg_diep[0].ctl &= ~DEPCTL_MPSIZ(0x7ff);
    otgd->dctl |= DCTL_CGINAK;
    otg->gintsts = GINT_ENUMDNE;
    core.enumDone();
    return true;
  }
  if (gintsts & GINT_USBRST) {
    handle_reset(core);
    otg->gintsts = GINT_USBRST;
    return true;
  }
  if (gintsts & GINT_RXFLVL) {
    handle_rx_transfer();
    return true;
  }
  return false;
}

void Dwc2::setAddress(uint8_t addr) {
  otgd->dcfg = (otgd->dcfg & ~DCFG_DAD(0x7f)) | DCFG_DAD(addr);
}

void Dwc2::configureEp(uint8_t epnr, gwusb::EpType type, uint16_t size) {
  const bool in = epnr & 0x80;
  epnr &= 0x7f;
  if (epnr >= NR_EP) return;
  Ep &ep = eps[epnr];
  const uint32_t t = (uint32_t)type;

  if (in || epnr == 0) {
    otgd->daintmsk |= 1u << epnr;
    if (!(otg_diep[epnr].ctl & DEPCTL_USBAEP))
      otg_diep[epnr].ctl |= DEPCTL_MPSIZ(size) | DEPCTL_EPTYP(t) | DEPCTL_TXFNUM(epnr) |
                            DEPCTL_SD0PID | DEPCTL_USBAEP;
    ep.tx_ready = true;
  }
  if (!in) {
    otgd->daintmsk |= 1u << (epnr + 16);
    if (!(otg_doep[epnr].ctl & DEPCTL_USBAEP))
      otg_doep[epnr].ctl |= DEPCTL_MPSIZ(size) | DEPCTL_EPTYP(t) | DEPCTL_SD0PID | DEPCTL_USBAEP;
    if (epnr == 0) {
      ep.rx = rx_buf0;
      ep.rx_nr = 1;
    } else {
      ep.rx = rx_bufn;  // the one multi-packet buffer (only EP 2 receives)
      ep.rx_nr = sizeof rx_bufn / sizeof rx_bufn[0];
    }
    ep.rxc = ep.rxp = 0;
    ep.rx_active = false;
    prepare_rx(epnr);
  }
}

int Dwc2::rxReady(uint8_t epnr) {
  Ep &ep = eps[epnr];
  return ep.rx && ep.rxc != ep.rxp ? (int)rxAt(ep, ep.rxc).count : -1;
}

void Dwc2::read(uint8_t epnr, void *buf, uint32_t len) {
  Ep &ep = eps[epnr];
  if (!ep.rx || ep.rxc == ep.rxp) return;
  RxBuf &b = rxAt(ep, ep.rxc++);
  if (buf && len) memcpy(buf, b.data, len < b.count ? len : b.count);
  prepare_rx(epnr);
}

bool Dwc2::txReady(uint8_t epnr) { return eps[epnr].tx_ready; }

// Batching is a diagnostic control, initially one packet as Greaseweazle. Every transfer must
// stop at the pacing boundary, including when its FIFO-sized batch doesn't divide 4096.
uint32_t Dwc2::txMax(uint8_t epnr) {
  if (epnr != gwusb::EP_TX) return MPS;
  if (packetBytes < MPS) return packetBytes;
  uint32_t bytes = txWords[epnr] * 4 - (txWords[epnr] * 4) % MPS;
  if (bytes > packetLimit * MPS) bytes = packetLimit * MPS;
  const uint32_t left = bulkBurst < BULK_READ_BYTES ? BULK_READ_BYTES - bulkBurst : BULK_READ_BYTES;
  return bytes < left ? bytes : left;
}

void Dwc2::write(uint8_t epnr, const void *buf, uint32_t len) {
  volatile OtgDiep &diep = otg_diep[epnr];
  // Reloads retain the original packetization even if a diagnostic limit changed meanwhile.
  const bool recovery = epnr == gwusb::EP_TX && buf == txw.data;
  if (!recovery && len > txMax(epnr)) len = txMax(epnr);
  const uint32_t mps = epnr == 0 ? MPS : (diep.ctl & 0x7ff);
  const uint32_t pkts = len == 0 ? 1 : (len + mps - 1) / mps;
  if (epnr == gwusb::EP_TX) {
    // A recovery reload is the same packet, not new stream data. Count only original writes.
    if (buf != txw.data) {
      if (bulkBurst >= BULK_READ_BYTES) {
        if (paceUs != 0) {
          const int64_t before = esp_timer_get_time();
          if (paceUs == PACE_LEGACY) {
            vTaskDelay(pdMS_TO_TICKS(BULK_READ_GAP_MS));
          } else {
            // Yield for the whole scheduler ticks, then wait only the remainder. A one-tick
            // sleep alone can be almost zero; the deadline guarantees the requested gap.
            const TickType_t ticks = pdMS_TO_TICKS((uint32_t)paceUs / 1000);
            if (ticks) vTaskDelay(ticks);
            const int64_t remaining = paceUs - (esp_timer_get_time() - before);
            if (remaining > 0) esp_rom_delay_us((uint32_t)remaining);
          }
          const uint32_t elapsed = (uint32_t)(esp_timer_get_time() - before);
          paceCount++;
          paceTotal += elapsed;
          if (elapsed < paceMin) paceMin = elapsed;
          if (elapsed > paceMax) paceMax = elapsed;
        }
        bulkBurst = 0;
      }
      txw.offset = txStreamOffset;
      if (len % MPS || !len) txStreamOffset = 0;
      else txStreamOffset += len;
      if (len % MPS || !len) bulkBurst = 0;  // a short packet ends the host read
      else {
        if (bulkBurst + len > BULK_READ_BYTES) txBoundaryCrossings++;
        bulkBurst += len;
      }
    }
    // The FIFO must be empty between packets. If words were left behind, sending them ahead of
    // this packet would corrupt the stream: drop them.
    if ((diep.txfsts & 0xffff) != txWords[epnr]) {
      flush_tx_fifo(epnr);
      txLeftovers++;
    }
    if (buf != txw.data && len) memcpy(txw.data, buf, len < sizeof txw.data ? len : sizeof txw.data);
    txw.len = len;
    txw.at = esp_timer_get_time();
    diep.intsts = DIEPINT_NAK | DIEPINT_ITTXFE;
  }
  if (epnr == gwusb::EP_TX) txw.pid = (diep.ctl >> 16) & 1;
  start_in(diep, TSIZ_PKTCNT(pkts) | len, buf, epnr, len);
  eps[epnr].tx_ready = false;
}

bool Dwc2::suspended() const { return otgd->dsts & 1u; }  // DSTS.SUSPSTS

void Dwc2::service() {
  // Safety net. Before FIFO access was made atomic, the controller now and then kept NAKing the
  // host's IN tokens although a whole packet was in the bulk IN FIFO (protocol doc §6.1). It has
  // not been seen since; if it happens (a packet older than 20 ms, and the host polled and was
  // NAKed since it was loaded), the packets not yet acknowledged are loaded again; `usb` counts
  // reloads. That is safe: the host hasn't seen them and the data toggle hasn't moved on past
  // them. A host that has simply stopped reading sends no IN tokens, so nothing happens.
  volatile OtgDiep &diep = otg_diep[gwusb::EP_TX];
  if (eps[gwusb::EP_TX].tx_ready || esp_timer_get_time() - txw.at < TX_WEDGE_US) return;
  const uint32_t f = diep.intsts;
  if ((f & DIEPINT_XFRC) || !(f & (DIEPINT_NAK | DIEPINT_ITTXFE))) return;
  diep.ctl |= DEPCTL_SNAK;
  waitFor([&] { return (diep.intsts & DIEPINT_INEPNE) != 0; }, 1000);
  if ((diep.intsts & DIEPINT_XFRC) || ((diep.tsiz >> 19) & 0x3ff) == 0) {
    diep.ctl |= DEPCTL_CNAK;  // it went out after all: let process() see the completion
    return;
  }
  diep.ctl |= DEPCTL_EPDIS | DEPCTL_SNAK;
  waitFor([&] { return (diep.intsts & DIEPINT_EPDISD) != 0; }, 1000);
  diep.intsts = DIEPINT_INEPNE | DIEPINT_EPDISD;
  if ((diep.intsts & DIEPINT_XFRC) || ((diep.tsiz >> 19) & 0x3ff) == 0) return;  // sent meanwhile
  // PKTCNT counts the packets not yet acknowledged: resend only those.
  const uint32_t total = txw.len ? (txw.len + MPS - 1) / MPS : 1;
  const uint32_t left = (diep.tsiz >> 19) & 0x3ff;
  const uint32_t sent = left <= total ? (total - left) * MPS : 0;
  flush_tx_fifo(gwusb::EP_TX);
  txRecoveries++;
  eps[gwusb::EP_TX].tx_ready = true;
  const uint32_t rest = txw.len > sent ? txw.len - sent : 0;
  memmove(txw.data, (uint8_t *)txw.data + sent, rest);
  write(gwusb::EP_TX, txw.data, rest);
}

void Dwc2::abortTx(uint8_t epnr) {
  // DWC2 IN endpoint disable: NAK, wait until effective, disable, wait, then flush its FIFO.
  volatile OtgDiep &diep = otg_diep[epnr];
  if (diep.ctl & DEPCTL_EPENA) {
    diep.ctl |= DEPCTL_SNAK;
    waitFor([&] { return (diep.intsts & DIEPINT_INEPNE) != 0; }, 1000);
    diep.ctl |= DEPCTL_EPDIS | DEPCTL_SNAK;
    waitFor([&] { return (diep.intsts & DIEPINT_EPDISD) != 0; }, 1000);
    diep.intsts = DIEPINT_INEPNE | DIEPINT_EPDISD | DIEPINT_XFRC;
  }
  flush_tx_fifo(epnr);
  diep.tsiz = 0;
  eps[epnr].tx_ready = true;
  if (epnr == gwusb::EP_TX) {
    bulkBurst = 0;
    txStreamOffset = 0;
  }
}

void Dwc2::clearHalt(uint8_t ep) {
  const uint8_t n = ep & 0x7f;
  if (n >= NR_EP) return;
  // Clear STALL; for a non-control endpoint also restart the data toggle at DATA0.
  const uint32_t pid = n ? DEPCTL_SD0PID : 0;
  if (ep & 0x80) clearHaltsIn++;
  else clearHaltsOut++;
  if (ep & 0x80) otg_diep[n].ctl = (otg_diep[n].ctl & ~DEPCTL_STALL) | pid;
  else otg_doep[n].ctl = (otg_doep[n].ctl & ~DEPCTL_STALL) | pid;
}

void Dwc2::stall(uint8_t epnr) {
  otg_diep[epnr].ctl |= DEPCTL_STALL;
  otg_doep[epnr].ctl |= DEPCTL_STALL;
}

}  // namespace usbdwc2
