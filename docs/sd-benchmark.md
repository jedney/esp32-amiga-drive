# SD card benchmark: SPI (firmware 0.147) and SDMMC 4-bit (firmware 0.168)

The SPI card module was replaced by a 4-bit SD-mode (SDMMC) breakout in 0.148. This file has the SDMMC results and the comparison first, then the SPI baseline they were measured against.

## SDMMC 4-bit at 40 MHz high speed (firmware 0.168, 5 Dec 2026)
**Setup:** Adafruit 4682 breakout, SDMMC host slot 1 through the GPIO matrix (DESIGN §14), 40 MHz high speed, `sd.phase` 180°, `sd.drive` 2, `sd.bufKB` 32. Card "Y032V", 32 GB SDHC, FAT32, 32 KB clusters, freshly formatted. External power supply, Wi-Fi connected. Raw CSVs in `temp/sd-bench-sdmmc-0.168/` (git-ignored): `bench_full_0168.csv`, `bench_quick_after_0168.csv`, the buffer-size runs `bq_buf{8,16,32,64}.csv`, and `bench_*_0167.csv` (the same at IDF's 8 KB buffer).

**A different card.** The SPI figures are from the SL16G, which was in a degraded state by the time the SDMMC bus worked (TEST_PLAN 0.154), so the comparison uses the Y032V. Reads depend mostly on the bus and compare fairly. Writes also depend on the card, so read write ratios as indicative.

### Before and after
| test (full run, 4 MB sequential tests) | SPI 20 MHz (in-spec baseline) | SPI 40 MHz forced (best case) | **SDMMC 4-bit 40 MHz** | vs SPI 20 |
|---|---|---|---|---|
| **Insert: read an 880 KB ADF into PSRAM** | 678 ms | 495 ms | **96 ms** | 7.1× |
| **Upload: write an 880 KB ADF** | 1.30 s | 1.19 s | **164 ms** | 7.9× |
| Save 1 track + `fsync`, p50 / max | 14.0 / 250 ms | 13.9 / 23 ms | **3.9 / 31 ms** | 3.6× |
| Save 10 tracks, p50 | – | 78 ms | **13.6 ms** | – |
| Save the whole disk | – | 1.17 s | **131 ms** | – |
| FATFS write / read, 32 KB, PSRAM | 0.72 / 1.29 MB/s | 0.69 / 1.78 | **6.52 / 11.17** | 9× / 8.7× |
| FATFS write / read, 32 KB, internal DMA | 0.80 / 1.52 MB/s | 1.07 / 2.23 | **7.10 / 13.71** | 8.9× / 9.0× |
| FATFS write, 512 B chunks | 0.146 MB/s | 0.014 (slowed) | **0.443** | 3.0× |
| Raw read / write, 64 KB | 1.58 / 0.86 MB/s | 2.32 / 1.20 | **15.77 / 10.82** | 10× / 12.6× |
| Raw read, 512 B, p50 | – | 0.82 ms | **0.36 ms** | – |
| Random write over 16 MB, 512 B / 4 KB (p50) | 3.1 / 7.0 ms | 113 / 117 ms | **1.5 / 1.5 ms** | 2–4.7× |
| 100 small files: create / stat / read / unlink (p50) | – | 36 / 5.7 / 8.3 / 20 ms | **15 / 2.9 / 3.6 / 8.8 ms** | – |
| Core 1 free, raw 64 KB reads | 61 % | 45 % | **79 %** | – |
| Whole suite | 174 s | 476 s | **37 s** | 4.7× |
| `sd test` 256 MB (32 KB PSRAM blocks), write / read | 0.63 / 1.37 MB/s (firmware 0.80) | – | **5.68 / 10.58** | 9× / 7.7× |

Integrity passed in every run. No write slowdown appeared: the quick run after the full run matched the one before it.

### The copy buffer (`sd.bufKB`)
The S3's SDMMC host can't DMA to or from PSRAM (`SOC_SDMMC_PSRAM_DMA_CAPABLE` is undefined), so every PSRAM transfer goes through a temporary internal buffer, one card command per buffer-full. IDF's default is 8 KB. Quick runs, same card:

| | 8 KB (IDF) | 16 KB | **32 KB (default)** | 64 KB |
|---|---|---|---|---|
| ADF read (insert) | 132 ms | 115 ms | **96 ms** | 97 ms |
| ADF write (upload) | 301 ms | 215 ms | **175 ms** | 160 ms |
| Save the whole disk | 241 ms | 185 ms | **154 ms** | 151 ms |
| FATFS read / write, 32 KB PSRAM | 7.4 / 3.6 MB/s | 9.2 / 4.8 | **11.0 / 6.4** | 10.7 / 6.3 |

The buffer exists only during a transfer (the driver allocates it and falls back to a smaller one if RAM is short). Internal RAM stayed above 99 KB free during `sd test` and the latency probe, and the full bench, which allocates 96 KB of its own DMA buffers, never took it below 54 KB.

### What it says about SDMMC
- **Reads are 7–10× faster**, and the 880 KB insert dropped from half a second to under a tenth.
- **The CPU is freed:** the host works by DMA and interrupts, so core 1 is 79 % free during large reads (45–61 % on SPI).
- **The PSRAM bounce is the remaining cost:** internal-DMA buffers still beat PSRAM by ~20 % on reads and ~10 % on writes at 32 KB; at IDF's 8 KB it was ~50 %.
- **USB is unaffected:** `latency_probe --mode mixed` for 60 s during `sd test 256` gave a worst reply of 18.4 ms (limit 250), with no timeout or corrupt stream; the main loop's longest gap was 10.0 ms.
- **Bring-up faults on the way (TEST_PLAN 0.148–0.168):** a faulty D2 on the first breakout; DET floating with a card in (fixed by the internal pull-up); writes failing at 20 MHz with IDF's 90° output phase (fixed by `sd.phase` 180°); an unbranded card that stored no writes.

---

# The SPI baseline (firmware 0.147, 4 Dec 2026)

The baseline for comparing the SPI card module with the 4-bit SD-mode (SDMMC) breakout that replaced it.

## How to run it
- Console `sd bench quick` (~45 s on a healthy card) or `sd bench` (full; see the warning below). It runs in the SD task and prints CSV to the log:
  - `bench,<test>,<bytes>,<io µs>,<MB/s>,<core-1 CPU free %>`
  - `bench-lat,<test>,<n>,<min µs>,<p50>,<avg>,<p99>,<max>`
- **Eject the disk first** (`remove`) so nothing else uses the card. Raw-sector tests write only inside a contiguous test file the bench creates, so the file system is safe. Every run ends with an integrity pass: 1–4 MB of per-sector patterns written raw, read back and compared.
- `main/sd_bench.cpp` depends only on `sdmmc_card_t` and the VFS, not on the bus. From 0.148 (the swap) the `bench-info,card` line says `host sdmmc 4-bit` and whether the card is in high speed.
- **Compare like with like:** use `quick` on both buses, on a card in a fresh state. Read the warning about card state first.
- "CPU free" is the share of core 1 (the SD task's core) that a priority-0 task still got during the test, against an idle baseline. The SPI host busy-polls, so this is low.
- Raw logs are in `temp/sd-bench-spi-0.147/` (git-ignored): `full40*.log`, `quick.log`, `q20.log`.

## Setup
SanDisk "SL16G" SDHC 16 GB, FAT32, 32 KB clusters. SPI2 on the IO_MUX pins at a forced 40 MHz (`sd.mhz 40`; the card agrees to only 20 MHz over SPI). FATFS sector cache per file, buffers in PSRAM. Wi-Fi was connected throughout.

## Results at 40 MHz (forced), fresh card state
From the full run (4 MB per sequential test). The 512-byte write figure is from the quick run (see the warning).

### Through the file system (FATFS, `write()`/`read()`)
| chunk | buffer | write MB/s | read MB/s | read CPU free |
|---|---|---|---|---|
| 512 B | PSRAM | 0.14 (1 MB) / 0.014 (4 MB, card degraded) | 0.49 | 5 % |
| 4 KB | PSRAM | 0.59 | 1.43 | 26 % |
| 32 KB | PSRAM | 0.69 | 1.78 | 33 % |
| 128 KB | PSRAM | 0.68 | 1.73 | 32 % |
| 32 KB | internal DMA | **1.07** | **2.23** | 43 % |

### Raw sectors (`sdmmc_read/write_sectors`: the bus and card, no FATFS)
| transfer | read MB/s | read p50 latency | write MB/s | write p50 latency |
|---|---|---|---|---|
| 1 sector (512 B) | 0.56 | 0.82 ms | 0.18 | 2.8 ms |
| 8 sectors (4 KB) | 1.49 | 2.5 ms | 0.53 | 6.0 ms |
| 64 sectors (32 KB) | 2.23 | 13.4 ms | 0.81 | 27 ms (p99 172 ms) |
| 128 sectors (64 KB) | **2.32** | 25.8 ms | **1.20** | 51 ms |
| 64 sectors, PSRAM buffer | 1.78 | 16.8 ms | 0.51 | 39 ms (max 872 ms) |

- Random reads (500 each): 512 B p50 0.99 ms, p99 2.9 ms; 4 KB p50 2.6 ms, p99 8.0 ms.
- Random writes within 4 MB (quick run): 512 B p50 3.1 ms; 4 KB p50 6.0 ms.
- Random writes spread over 16 MB (full run): **~113 ms each, whatever the size**. This is the card's own garbage collection, not the bus. See the warning below.

### What the drive actually does
| operation | result |
|---|---|
| Insert: read an 880 KB ADF in one `read()` into PSRAM | 495 ms avg, 499 ms max (1.73 MB/s) |
| Upload: write an 880 KB ADF (`.part`, `fsync`, rename) | 1.19 s avg, 1.21 s max (0.72 MB/s) |
| Save 1 track (5.5 KB) + `fsync` into the open image | p50 13.9 ms, max 23 ms |
| Save 10 tracks + `fsync` | p50 78 ms, max 190 ms |
| Save the whole disk + `fsync` | 1.17 s avg, 1.35 s max |
| 100 small files (4 KB): create / stat / read / unlink | 36 / 5.7 / 8.3 / 20 ms each; `readdir` of 100 entries 13 ms |

### Clock scaling (quick runs, reads only: writes in the 20 MHz run were degraded)
| | 40 MHz forced | 20 MHz (in spec) |
|---|---|---|
| raw read, 64 KB transfers | 2.36 MB/s | 1.58 MB/s |
| FATFS read, 32 KB, PSRAM | 1.78 MB/s | 1.30 MB/s |
| FATFS read, 32 KB, internal DMA | 2.21 MB/s | 1.53 MB/s |
| ADF read (insert) | 497 ms | 674 ms |

The 10 MHz run was abandoned: the card had slowed down (see below), so its writes would have been meaningless. A clean 20 MHz rerun is at the end.

### System impact (during the bench and SD load)
- Main loop: longest gap 9.0–9.3 ms during every run (no SD-caused stall).
- USB (`latency_probe --mode mixed`, 30 s during `sd test 16`): worst reply 26 ms (limit 250), 0 timeouts, 0 corrupt streams, 10.2 MB of flux streamed.
- Internal heap minimum: 61 KB during the full bench, which allocates 96 KB of internal DMA buffers itself. It was 125 KB otherwise.

## What it says about SPI
- **The bus is the read ceiling.** 40 MHz SPI is 5 MB/s raw; the best read reached 2.32 MB/s (46 %). Per-command overhead dominates small transfers: a 512-byte read costs 0.82 ms, against 0.1 ms of clock time.
- **SPI costs CPU.** With large reads, core 1 is only 33–45 % free, and 5–7 % with 512-byte reads. The host spins on the bus. SDMMC uses DMA and interrupts, so this figure should rise most after the swap.
- **The PSRAM bounce buffer costs 20 % on reads and 35–40 % on writes.** Everything the drive does (image loads, saves, uploads) goes PSRAM → temporary internal 8 KB DMA buffer → card. The SD-mode host may have the same limit; measure the `psram` vs `dma` lines again after the swap.
- **Writes are limited by the card as much as by the bus:** 1.2 MB/s raw at best, and the card's busy time dominates small writes.

## The write slowdown: it happened at forced 40 MHz, not at 20 MHz
**At 40 MHz (forced):** the full run's random writes over 16 MB took about 113 ms per write command, whatever the size. After that, every write command did the same, sequential ones included (0.004–0.35 MB/s). Reads were unaffected.
- The slowdown lasted through the next run (whose clock had been set to 20 MHz) and through an ESP32 reset (which doesn't power-cycle the card module).
- It had cleared by the time the 20 MHz rerun started. The board had restarted for an unrecorded reason, possibly a power cycle.
- The full run's first test (4 MB in 512-byte writes) was already partly affected: 0.014 MB/s, against 0.14 MB/s for 1 MB in the quick run just before it.

**At 20 MHz (in spec), same sequence (quick, full, quick) from a healthy card:**
- No slowdown at any point.
- Random writes over 16 MB: p50 3.1 ms (512 B) and 7.0 ms (4 KB), max 19 ms.
- The 4 MB test in 512-byte writes: 0.146 MB/s.
- The quick run after the full run matched the one before it (`save-1track` p50 13.8 ms, random 512-byte write p50 3.0 ms). The full suite took 174 s, against 476 s at 40 MHz. Integrity passed in every run.

**Conclusion:** the forced 40 MHz clock is the most likely cause. It is outside the SD specification over SPI, and the card agrees only to 20 MHz. This rests on one sequence at each clock: the 40 MHz runs were the first on this card, and the 40 MHz sequence hasn't been repeated on a power-cycled card. The mechanism is unknown, because nothing reported an error.

### Full runs side by side (4 MB sequential tests, fresh card each time)
| test | 40 MHz forced | 20 MHz |
|---|---|---|
| FATFS write, 512 B chunks | 0.014 MB/s (slowdown starting) | 0.146 MB/s |
| FATFS write / read, 32 KB, PSRAM | 0.69 / 1.78 MB/s | 0.72 / 1.29 MB/s |
| FATFS write / read, 32 KB, internal DMA | 1.07 / 2.23 MB/s | 0.80 / 1.52 MB/s |
| ADF read (insert) | 495 ms | 678 ms |
| ADF write (upload) | 1.19 s | 1.30 s |
| Save 1 track, p50 / max | 13.9 / 23 ms | 14.0 / 250 ms (one outlier) |
| Raw read / write, 64 KB | 2.32 / 1.20 MB/s | 1.58 / 0.86 MB/s |
| Random write over 16 MB, 512 B / 4 KB (p50) | 113 / 117 ms | 3.1 / 7.0 ms |
| Core 1 free, raw 64 KB reads | 45 % | 61 % |
| Whole suite | 476 s | 174 s |

Raw logs are in `temp/sd-bench-spi-0.147/` (`r20quick.log`, `r20full.log` and `r20after.log` for 20 MHz).

**For the comparison after the swap:** use the 20 MHz figures as the in-spec SPI baseline, and treat the 40 MHz ones as a best case that isn't reliable. Start from a power-cycled card, and check that `sd bench quick` gives `save-1track` p50 ≈ 13 ms before you record anything.
