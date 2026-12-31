# How the P100 overclock works

This project uses two Linux kernel modules plus a boot service. Nothing is
written to the GPU SPI flash: all changes are in the driver's RAM copy of the
vBIOS and in volatile PLL/VID registers. A reboot clears them.

The target hardware is the **Tesla P100 PCIe 16GB**, GP100, PCI ID
`10de:15f8`, 56 SMs, 4096-bit HBM2.

## 1. Core/RAM-vBIOS module: `src/vbios_patch.c`

`vbios_patch` installs a `kretprobe` on the NVIDIA RM function
`_nv059940rm`. That function parses the vBIOS buffer during driver load. The
module inspects the buffer at its entry/return and patches the volatile copy
before/after parsing, then updates the vBIOS checksum fields used by the
driver.

### Matching and validation

Before patching, the module identifies the vBIOS layout from the card's stock
values. If none of the known layouts matches, it refuses to patch instead of
writing random offsets:

- P-State records: high-14-bit field must be `0x0a61` (2657 = 2 × 1328.5 MHz)
- VP slots: must contain `0x02984a61`
- VFE clamp constants: must contain float `2656.0` (`0x45261000`)
- AVFS coefficients: all 20 stock patterns must match
- HBM PLL/packed/table fields and power fields: stock patterns must match

Supported layouts are auto-detected by these signatures:

- `86.00.4D.00.01` (PCIR rev `0x85`)
- `86.00.41.00.06` (PCIR rev `0x84`)

### Offsets patched

Logical vBIOS offsets (the driver buffer uses a `0xaa55` layout with a `0xa00`
base; `rom_map()` handles both NVGI and legacy images):

| Purpose | `86.00.4D.00.01` | `86.00.41.00.06` | Stable patch |
|---|---|---|---|
| P0 GPC/XBAR/LTC/SYS max fields | `0xbb38`, `0xbb3e`, `0xbb44`, `0xbb50` | `0xbb26`, `0xbb2c`, `0xbb32`, `0xbb3e` | `2657 → 3113` (1556 MHz ceiling) |
| Virtual P-State slots | `0xbbd7`, `0xbc00` | `0xbbc3`, `0xbbec` | packed `3113 \| 3113<<14` |
| VFE AVFS frequency clamps | `0xc200`, `0xc290` | `0xc1ec`, `0xc27c` | float `2656 → 3113` |
| 20 VFE AVFS quadratic coefficients | `0xc2a8..0xc3fc` | `0xc294..0xc3e8` | scaled for the 1556 target |
| HBM PLL word | `0x9620` | `0x9625` | NDIV 60 → 810 MHz |
| HBM packed clock fields (5) | `0xbb4a`, `0xbb91`, `0xbc35`, `0xbc5e`, `0xbc87` | `0xbb38`, `0xbb7d`, `0xbc21`, `0xbc4a`, `0xbc73` | 715 → 810 MHz |
| HBM clock table entries (2) | `0x80ec`, `0xbb48` | `0x80e4`, `0xbb36` | 715 → 810 MHz |
| Power envelope rated/max fields | `0xcdfc`, `0xce00` | `0xcdd7`, `0xcddb` | `250 W → 300 W` |

The patch is written into the driver's RAM vBIOS image and checksummed; it
does not modify the card's flash ROM.

### AVFS behavior and an important caveat

The stable 1556 profile is the original tested patch. It scales the 20 AVFS
coefficients in the VFE frequency model by `3113 / 2657` and raises the VFE
clamps to `3113`.

That means the AVFS control loop solves the stock curve at `P = 2657` — the
stock **1328.5 MHz** point — rather than raising voltage for 1556 MHz. On the
reference card this produces roughly **0.80–0.85 V** on the core rails instead
of the ~1.0 V that the stock VFE curve would normally ask for at 1556 MHz.

Consequences:

- 1556 MHz runs cool and with low power, and the final stable tests passed
  without uncorrectable ECC at 1556 / 810 / 300 W.
- 1607 MHz and above failed under this under-volted scheme (Xid 48/172,
  GPC5 SM SRAM ECC errors, and at higher steps Xid 13/31/hangs).
- The stable patch is therefore deliberately fixed at **1556 MHz**. It is not
  a safe way to reach 1607, 1645, 1670, 1747 or 1797 MHz.
- A corrected-AVFS + configurable voltage experiment was done during
  development but increased power to ~350–395 W and hit the 80 °C thermal
  limit; it did not produce a better sustained production result and is not
  included as an installer option.

The module also raises all four P-State fields (GPC and XBAR/LTC/SYS). An
uncore-stock experiment is documented in [BENCHMARKS.md](BENCHMARKS.md).

### Unloading

Unloading the module does not by itself restore vBIOS RAM state; an NVIDIA
driver reload/reboot does. The boot service always starts from a fresh driver
load.

## 2. HBM2 PLL module: `src/p100_hbm_pll.c`

The P100's HBM2 clock is set by the GP100 FBPA HBMPLL. The module targets the
first PCI device `10de:15f8`, maps BAR0 with `pci_iomap`, and makes a strict
survey before any write:

- `PMC_BOOT_0` canary at `0x0` must read `0x130000a1`.
- Four FBPA sites:
  - CFG `0x909248`, `0x919248`, `0x929248`, `0x939248`
  - COEFF `0x909250`, `0x919250`, `0x929250`, `0x939250`
- Each CFG must have lock bit `0x20`.
- All four COEFF words must match and have MDIV=1 or 2 and PLDIV=1.
- Fault words (`0xffffffff` or `0xbad0xxxx`) abort the operation.

The write is a **single broadcast** to `0x9a1250` (the broadcast window is
write-only; do not read it). After the write the module waits for lock and
reads back all four unicast COEFF sites. On any failure it attempts a rollback
to the original coefficient and verifies it.

Register encoding:

```text
HBMPLL_COEFF = (PLDIV << 16) | (NDIV << 8) | MDIV
HBM clock    = 27 MHz * NDIV / (2 * MDIV * PLDIV)
```

For P100 stock: `COEFF = 0x00013501` → NDIV 53, MDIV 1, PLDIV 1 →
**715.5 MHz**.

| NDIV | HBM clock | Notes |
|---:|---:|---|
| 53 | 715.5 MHz | stock |
| 56 | 756 MHz | tested stable |
| 57 | 769.5 MHz | tested stable |
| 58 | 783 MHz | tested stable |
| 59 | 796.5 MHz | tested stable |
| 60 | **810 MHz** | **final recommended profile** |
| 61 | 823.5 MHz | tested, marginal heat risk |
| 62 | 837 MHz | cool-only, hot-error risk |
| 63 | 850.5 MHz | experimental, no consistent gain |
| 64+ | 864 MHz+ | known failures (wrong tokens/ECC/hang) |

The module has no persistent write and no unload restore by design; the boot
service reapplies the desired NDIV on every boot. The installer limits NDIV
to **53–62**; 60 is the tested default.

## 3. Boot service: `scripts/p100-oc-boot.sh`

The systemd unit runs before display managers, Docker and
`nvidia-persistenced`:

1. Read `/etc/p100-oc.conf` (`CORE_MHZ`, `POWER_W`, `MEM_NDIV`, `MEM_CLK`,
   optional `GPU_BDF`).
2. Stop display managers / persistence helpers.
3. Unload any old custom modules and unload the NVIDIA driver stack.
4. `modprobe nvidia`; insert `vbios_patch.ko` with the RAM-vBIOS parameters.
5. Detect the P100 PCI bus ID automatically (`nvidia-smi` query, or use
   `GPU_BDF`).
6. `nvidia-smi -pm 1`; insert `p100_hbm_pll.ko` with `allow_write=1` to write
   HBM NDIV; unload the PLL module.
7. Reload the NVIDIA driver (and reinsert `vbios_patch` if the unload cycle
   requires it) so telemetry and supported application clocks refresh.
8. Apply the application clocks with
   `nvidia-smi -i <BDF> -ac <MEM_CLK>,<CORE_MHZ>`.
9. Print the final clocks and power limit to the journal.

This is a single-user, single-P100 tested flow. Container model loading is not
part of the service; start your inference container after boot completes.

## 4. Monitoring

`scripts/p100-monitor.py` is a read-only helper. It reports:

- `clocks.sm`, `clocks.mem`
- `power.draw`, `power.limit`
- `temperature.gpu`
- `utilization.gpu`, `utilization.memory`
- `clocks_throttle_reasons.active` (bit flags; e.g. `0x20` = thermal
  slowdown, `0x4` = SW power cap)
- volatile corrected/uncorrectable ECC
- theoretical HBM bandwidth `mem_MHz * 1.024 GB/s`
- estimated bandwidth = `utilization.memory % × theoretical`

`utilization.memory` is a coarse utilization counter, not a byte counter.
During long prefills the GPU is mostly SM-compute bound, so the estimate can
sit around 20 % (~170 GB/s) even while prefill is running at full SM load.

## Recovery

Because all changes are volatile, a normal reboot clears both the RAM vBIOS
patch and the HBM PLL. If a boot loop occurs, boot with the P100 removed or
blacklist the NVIDIA/custom modules, then run `scripts/uninstall.sh` from a
rescue system. Never attempt an SPI flash recovery unless the flash was
modified separately; this project does not flash the ROM.
