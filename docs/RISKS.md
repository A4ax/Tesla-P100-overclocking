# Risks, failure modes and recovery

This project is **unsupported overclocking** of an end-of-life datacenter GPU.
Read this before running `install.sh`.

## What can go wrong

1. **Under-voltage / timing failures on the SM SRAM**
   - The stable 1556 profile uses a scaled VFE AVFS curve that runs around
     **0.80–0.85 V** on the core rails.
   - If the card is hot, weak, or the GPU is at a higher core clock, SM
     register-file SRAM can produce corrected or uncorrectable ECC errors.
   - Typical kernel messages:
     - `NVRM: Xid 48` — uncorrectable double-bit error in SM/L2/DRAM
     - `NVRM: Xid 172` — SM uncorrectable SRAM error in a GPC/TPC
     - `NVRM: Xid 13` — graphics exception / ESR secondary to the above
     - `Xid 31` — MMU fault
   - Uncorrectable SM SRAM errors are **not repaired by page retirement**
     (retirement applies to device memory). A weak GPC can fail repeatedly.
   - On the reference card, GPC5 TPC4/TPC3 was the recurring failure site
     during higher-clock experiments. No supported software can give one GPC
     its own voltage limit; all SMs share the same rails.

2. **HBM2 errors and permanent page retirement**
   - The HBM module writes a live HBMPLL broadcast; it does not retrain the
     HBM PHY or change DRAM timings/voltage.
   - PLL lock and readback of all four sites does **not** prove data integrity.
   - Higher NDIV values caused wrong tokens, ECC double-bit errors, Xid 62
     PMU halts, or a full GPU wedge on the reference card.
   - A DBE can retire an HBM page permanently (`Xid 63` / retired pages).
     The installer caps NDIV at **62**, and the default is **60 (810 MHz)**.

3. **Thermal throttling**
   - The P100 reaches its ~80 °C software thermal slowdown (`0x20`) under
     long prefill; clocks drop (observed as low as ~760–1,000 MHz depending on
     run and cooling).
   - Sustained high temperatures accelerate degradation. Ensure adequate
     server airflow/heatsink contact. Passive P100 cards need chassis airflow.

4. **Power delivery**
   - Stock PCIe P100 is rated **250 W**. The tested profile raises the vBIOS
     power limit to **300 W**.
   - PCIe slot (75 W) + 8-pin (150 W class) and the board VRM are not rated
     for arbitrary power; do not set 450–650 W with this toolkit. Raising the
     vBIOS limit does not upgrade physical power delivery.
   - Poor PSU/connector contact can cause reboots or connector damage.

5. **Driver/kernel lockups**
   - Loading/unloading the NVIDIA driver while a display manager, container,
     or CUDA process is running can hang the system or leave the GPU in a bad
     state.
   - The boot service attempts to stop common display/persistence services
     and unloads the driver before boot workloads start, but you must not run
     it interactively while clients are active.
   - A stuck GPU may leave processes in `D` state; a clean reboot (or full
     power cycle if reboot cannot complete) is required.

6. **Compatibility**
   - `vbios_patch` supports the P100 PCIe 16GB GP100 layouts for vBIOS
     `86.00.4D.00.01` (PCIR rev `0x85`) and `86.00.41.00.06` (PCIR rev `0x84`),
     auto-detected by stock patterns. It checks stock patterns at every offset
     it touches and refuses to patch on mismatch; still, only use on a P100
     PCIe 16GB (`10de:15f8`). Other vBIOS layouts need their own offset table
     and validation.
   - Other driver versions may change `_nv059940rm` behavior or vBIOS parsing.
   - The HBM module targets the first `10de:15f8` device; multi-P100 systems
     are not validated.

## Stop conditions

Stop using the overclock and uninstall/reboot if you see any of:

- Any new `Xid 48`, `Xid 172`, `Xid 13`, `Xid 31`, `Xid 62`, `Xid 63`, or
  `Xid 154` in `dmesg`/journal.
- Any increase in volatile or aggregate **uncorrectable** ECC.
- Any new retired page (beyond the card's pre-existing history).
- Repeated corrected-ECC bursts or wrong model output.
- GPU processes stuck in `D` state, container restart loops, or a hung
  `nvidia-smi`.
- HBM kernel log `PRI fault`, `bad0xxxx`, or PLL readback/lock failures.

## Recovery

All overclock changes are volatile:

1. Reboot the machine. A normal reboot reloads stock vBIOS RAM contents and
   resets the PLL/voltage state.
2. If the machine will not boot or hangs before login, power off at the PSU,
   wait, and boot with the P100 removed or with the NVIDIA driver blacklisted
   (`module_blacklist=nvidia` or `modprobe.blacklist=nvidia` on the kernel
   command line). Mount the root filesystem and run `scripts/uninstall.sh` or
   remove `/etc/systemd/system/p100-oc-boot.service`, the boot script and
   `/usr/local/lib/p100-oc`.
3. Do **not** flash the GPU SPI ROM for a failed runtime overclock. This
   project does not alter flash.
4. If errors persist at completely stock settings after a cold boot, the
   card has likely suffered hardware degradation; test it in another system
   or contact the vendor/reseller.

## No warranty

There is no warranty, support or liability from the authors. You are
modifying power, clock and voltage behavior of hardware outside its
specification. See [LICENSE](../LICENSE).
