# Benchmarks and experiments

All throughput numbers below are from real Paseo chats served by the Strata
Qwen4-35B-A3B Q4_K_XL engine (`--prefill 33792`) on one Tesla P100 PCIe
16GB. They are not isolated synthetic GEMM timings. Prompt sizes are token
counts reported by Strata; "reused" is the conversation-cache prefix.

The final stable profile is **1556 MHz core / 810 MHz HBM / 300 W**.

## How the telemetry was collected

During each request, `nvidia-smi` was sampled every ~250 ms:

```text
clocks.sm, clocks.mem, power.draw, temperature.gpu,
utilization.gpu, utilization.memory,
clocks_throttle_reasons.active,
ecc.errors.corrected.volatile.total,
ecc.errors.uncorrected.volatile.total
```

HBM theoretical bandwidth:

```text
BW_GB/s = 1.024 × mem_clock_MHz
810 MHz  -> 829.4 GB/s
837 MHz  -> 857.1 GB/s
```

The reported "estimated bandwidth" is:

```text
estimated GB/s = utilization.memory / 100 × theoretical GB/s
```

`utilization.memory` is a coarse utilization counter, not a byte counter.
Long prefill is compute-bound, so 20–25 % average memory utilization at full
SM load is expected and is not a fault.

## Final stable profile: 1556 MHz / 810 MHz / 300 W

### Long-context runs (same Paseo agent, context grown step by step)

| Run | Total prompt | Reused | New tokens read | Prefill on new tokens | Decode | Drafts | Expert cache hit | Peak power | Peak temp | Throttle | ECC/Xid |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---|---|
| 30k fresh agent | 30,065 | 0 | 30,065 | **1,954.7 tok/s** (15,381 ms) | 136.2 tok/s (68/499 ms) | 44/58 | 96.2 % | 260.5 W | 55 °C | 0x0 | 0/0; Xid 0 |
| 64k follow-up | 64,190 | 30,132 | 34,058 | **1,846.2 tok/s** (18,448 ms) | 146.3 tok/s (48/328 ms) | 33/44 | 98.0 % | 255.7 W | 58 °C | 0x0 | 0/0; Xid 0 |
| 128k follow-up | 128,255 | 64,237 | 64,018 | **1,910.5 tok/s** (33,508 ms) | 142.0 tok/s (50/352 ms) | 39/49 | 98.1 % | 269.0 W | 65 °C | 0x0 | 0/0; Xid 0 |
| 256k follow-up | 256,059 | 128,304 | 127,755 | **1,823.5 tok/s** (70,059 ms) | 156.6 tok/s (8/51 ms) | 6/7 | 95.7 % | 281.8 W | 80 °C | 0x20 briefly | 0/0; Xid 0 |
| 500k follow-up | 500,352 | 256,066 | 244,286 | **1,572.5 tok/s** (155,346 ms) | 157.4 tok/s (64/407 ms) | 49/61 | 98.0 % | 282.3 W | 80 °C | 0x20 | 0/0; Xid 0 |
| ~1M same agent | 987,949 | 500,415 | 487,534 | **1,235.2 tok/s** (394,705 ms) | 106.0 tok/s (41/387 ms) | 24/41 | 98.3 % | 287.0 W | 80 °C | 0x20 | 0/0; Xid 0 |
| ~1M full re-prefill after container restart | 988,008 | 0 | 988,008 | **1,226.4 tok/s** (805,599 ms) | 111.7 tok/s (131/1,173 ms) | 89/130 | 98.7 % | 286.9 W | 80 °C | 0x20 | 0/0; Xid 0 |

Additional bandwidth/clock observations for the final profile:

| Run | HBM utilization (avg / peak) | Estimated bandwidth (avg / peak) | SM clock |
|---|---|---|---|
| 30k | 9.8 % / 36 % | 81 / 299 GB/s | 1556 MHz constant |
| 64k | 12.7 % / 36 % | 105 / 299 GB/s | 1556 MHz constant |
| 128k | 22.2 % / 36 % | 184 / 299 GB/s | 1556 MHz constant |
| 256k | ~21 % / 42 % | 177 / 348 GB/s | 1556 max; one dip to 1404 MHz |
| 500k | ~22–24 % / 49 % | 180–202 / 406 GB/s | 1556 max; dipped repeatedly (lowest ~759 MHz) |
| 987k same agent | ~19–24 % / 51 % | 161–201 / 423 GB/s | 1556 max; dipped to ~898 MHz |
| 988k re-prefill | ~19–22 % / 42 % | 158–183 / 348 GB/s | 1556 max; dipped to ~860 MHz |

Takeaways:

- Up to ~128k the 1556/810 profile held **1556 MHz** with no thermal slowdown.
- At 256k+ the card reaches the **80 °C** software thermal slowdown point
  (`clocks_throttle_reasons = 0x20`), and SM clocks drop under load. This is
  temperature-driven; power stayed below the 300 W limit.
- The HBM/PCIe path is not the long-prefill limiter; prefill is SM/HFMA2
  compute-bound, and long-context performance increasingly loses time to
  thermal throttling.

## HBM OC sweep (core left at the stable core configuration)

| NDIV | HBM clock | Theoretical BW | Outcome on reference card |
|---:|---:|---:|---|
| 53 | 715.5 MHz | 732.7 GB/s | stock |
| 56 | 756 MHz | 774.1 GB/s | verified, tested stable |
| 57 | 769.5 MHz | 787.9 GB/s | verified, tested stable |
| 58 | 783 MHz | 801.8 GB/s | verified, tested stable |
| 59 | 796.5 MHz | 815.6 GB/s | verified, tested stable |
| 60 | **810 MHz** | **829.4 GB/s** | **final choice: stable, cool** |
| 61 | 823.5 MHz | 843.3 GB/s | tested; marginal, no meaningful gain |
| 62 | 837 MHz | 857.1 GB/s | cool runs clean; hot-run wrong-token risk |
| 63 | 850.5 MHz | 870.9 GB/s | cool-only; erratic/idle; no consistent gain |
| 64 | 864 MHz | 884.7 GB/s | wrong model outputs |
| 65 | 877.5 MHz | 898.6 GB/s | failed initialization/container load |
| 66 | 891 MHz | 912.4 GB/s | HBM DBE; one permanently retired page |
| 68 | 918 MHz | 940.0 GB/s | Xid 62 PMU halt |
| 70 | 945 MHz | 967.7 GB/s | Xid 62; telemetry failure |
| 74 | 999 MHz | 1023.0 GB/s | PLL write/lock verified; GPU wedged on first real VRAM traffic; host reboot needed |

HBM2 JEDEC pin ceiling is 2.0 Gbps → NDIV 74 / ~999 MHz is the theoretical
ceiling, not a practical target. The FBPA PLL accepts a write and can assert
lock without retraining PHY/DRAM; lock/readback is not a stability test. The
retired HBM page from the 891 MHz trial is permanent (Xid 63 / page
retirement applies to device memory, not SM SRAM).

## Core OC experiments (not included in the stable installer)

The stable `vbios_patch.c` targets **1556 MHz** using the original AVFS
coefficient scaling. Higher targets with that same scheme were unsuccessful on
the reference card:

| Target | Result with old AVFS scaling |
|---:|---|
| 1556.72 MHz | stable production baseline; tests above |
| 1582.03 MHz | 30k: 1,988.1 tok/s; 143k: 1,941.1 tok/s; short tests; not used as final because the under-volt mechanism remained |
| 1607.34 MHz | initial run worked; later GPC5 uncorrectable SRAM/SRAM-like ECC (Xid 48/172) |
| 1708.59 MHz | Xid 48/172, ECC uncorrected/corrected, repeated container restarts |
| 1746.56 MHz / 450 W | booted but silently hung during model load |
| 1797.18 MHz | Xid 13/31/38; GPU error during load |

A generalized AVFS/voltage experiment was also run:

- The 20 AVFS words are coefficients of the VFE frequency-vs-voltage/temp
  model, not a voltage table. Multiplying all 20 by `target/2657` makes the
  loop solve `P = 2657` (the stock ~1328.5 MHz voltage point), producing only
  ~0.80–0.85 V even at higher clocks. That is the root cause of the 1556
  under-voltage behavior and the high-clock GPC5 failures.
- Restoring stock AVFS coefficients and adding a configurable VFE reliability
  ceiling/voltage path raised voltage correctly. Results at 1607/1645:
  - 1607 MHz / 1.10 V / 450 W: 30,065-token chat: 1,896.9 tok/s,
    max ~367 W, ~60 °C, SM clock dipped to ~1,417 MHz during the request.
  - 1645.31 MHz / 1.125 V / 450 W: 30,065-token chat: 1,890.1 tok/s,
    ~375.8 W, 62 °C; longer chats reached 81 °C and throttled heavily.
  - 1645 MHz / 1.025–1.10 V sweeps: 80–81 °C and slower sustained throughput;
    850 mV reduced the SM ceiling to ~1379 MHz.
  - Uncore-stock and 450 W tests did not eliminate the GPC5 SRAM failures at
    high clocks; GPC5 TPC4/TPC3 was the recurring failure site.
- Because higher voltage increased heat/power faster than it increased
  throughput, and the reference GPC5 showed ECC failures above 1556, the
  project was rolled back to the original **1556 / 810 / 300** profile.

A later OSS/patch check found an upstream Strata startup optimization
(`4cca98245`, unified startup pass). It does not apply standalone to the
custom P100 engine tree (64 intervening upstream commits changed the loader
APIs), and the reference loader already spends only ~1.1 s in GPU prefill;
most startup time is reading ~20 GiB of experts from disk. It was not applied.

## Notes on clock/voltage/uncore

- P100 has no end-user per-SM/per-GPC voltage control. All SMs share core
  rails; a weak GPC fails first. There is no ECC "fix" for SM SRAM; page
  retirement applies to HBM device memory only.
- The stable 1556 patch raises GPC and XBAR/LTC/SYS P-state maxima together;
  a GPC-only/uncore-stock test was done during development. At 1556/837 it
  measured similar short-prompt throughput (~1,955 tok/s prefill) and did not
  fix higher-clock GPC5 failures. The final toolkit restores the tested
  all-four-domain profile.
- Raising the power table above 300 W only changes limits/telemetry; stock
  P100 PCIe power delivery (8-pin + slot/VRM) is not rated for 450–650 W.
  Real high-wattage operation would require hardware power modifications and
  cooling validation.
