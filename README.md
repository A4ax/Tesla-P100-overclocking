# Tesla P100 Overclocking

RAM-vBIOS core overclock, HBM2 PLL overclock and boot-persistence scripts for
the **Tesla P100 PCIe 16GB** (`10de:15f8`, GP100), written for Linux systems
where the card is used for local LLM inference.

> **WARNING**
>
> This is unsupported, out-of-spec hardware overclocking. It can corrupt GPU
> memory/register-file state, hang the driver, cause persistent ECC errors,
> retire HBM pages, or make the machine unbootable until a power cycle.
> Use a card you can afford to lose, keep backups, and read
> [docs/RISKS.md](docs/RISKS.md) before installing.
>
> This repository is a **tested snapshot**, not a general-purpose tuning
> framework. The included stable profile is fixed to **1556 MHz core**. Do not
> raise the core target with this module; higher clocks were unstable on the
> reference card.

## Tested stable profile

| Setting | Value |
|---|---|
| Core target | **1556 MHz** (NAFLL NDIV 123, actual ~1556.72 MHz) |
| HBM memory | **810 MHz** (HBMPLL NDIV 60) |
| Power limit | **300 W** (vBIOS RAM patch; stock is 250 W) |
| Uncore | GPC + XBAR/LTC/SYS P-state max fields raised together |
| Persistence | systemd boot service; RAM-vBIOS + HBM PLL reapplied on every boot |
| Persistent GPU flash changes | **None** — vBIOS and PLL changes are volatile |
| Monitoring | `scripts/p100-monitor.py` (clocks, power, temp, throttle, ECC, estimated HBM bandwidth) |

The design goal is a **clean, repeatable boot-time OC** with a recovery path:
`install.sh` adds a systemd service and `uninstall.sh` removes it. A reboot
always returns the card to stock firmware clocks/voltage state.

## Strata P100 engine

These patches were developed alongside the P100-patched Strata Qwen4 engine.
For the matching engine notes and 1M-context configuration, see:

**https://github.com/A4ax/Strata/blob/qwen4-p100-terra/P100-QWEN4-1M.md**

The overclock repository here is independent of Strata and can be used with
that engine or with any other GPU workload.

## Measured results (reference P100 system)

Final profile: **1556 MHz core / 810 MHz HBM / 300 W**, real Paseo chats
through the Strata Qwen4-35B-A3B engine. Full tables, including failed trials,
are in [docs/BENCHMARKS.md](docs/BENCHMARKS.md).

| Context | Prefill | Decode | HBM estimate | Peak temp | Peak power |
|---|---:|---:|---:|---:|---:|
| 30k fresh | **1,954.7 tok/s** | 136.2 tok/s | avg ~81 / peak ~299 GB/s | 55 °C | 260 W |
| 64k (34k new) | **1,846.2 tok/s** | 146.3 tok/s | avg ~105 / peak ~299 GB/s | 58 °C | 256 W |
| 128k (64k new) | **1,910.5 tok/s** | 142.0 tok/s | avg ~184 / peak ~299 GB/s | 65 °C | 269 W |
| 256k (128k new) | **1,823.5 tok/s** | 156.6 tok/s | avg ~177 / peak ~348 GB/s | 80 °C | 282 W |
| 500k (244k new) | **1,572.5 tok/s** | 157.4 tok/s | avg ~180–202 / peak ~406 GB/s | 80 °C | 282 W |
| ~988k fresh prefill | **1,226.4 tok/s** | 111.7 tok/s | avg ~158–183 / peak ~348 GB/s | 80 °C | 287 W |

At longer contexts the card reaches its ~80 °C thermal-slowdown point and
clocks drop; no uncorrectable ECC or Xid errors were seen in the final tested
profile.

## Repository layout

```text
src/vbios_patch.c          RAM-vBIOS kretprobe patch (core/P-state/AVFS/power)
src/p100_hbm_pll.c         GP100 HBM PLL module (survey / verified NDIV write)
scripts/install.sh         Build + install modules, config and boot service
scripts/uninstall.sh       Remove service/modules/config (reboot to restore)
scripts/p100-oc-boot.sh    Boot service implementation
scripts/p100-monitor.py    Userspace telemetry + estimated HBM bandwidth
systemd/p100-oc-boot.service
docs/HOW-IT-WORKS.md       Register offsets, flow and design details
docs/BENCHMARKS.md         All measured runs, memory sweep and core trials
docs/RISKS.md              Safety, failure modes and recovery
```

## Requirements

- Tesla **P100 PCIe 16GB** (`10de:15f8`). Single-P100 systems are the tested
  target; the HBM module programs the first matching P100.
- Linux with the proprietary NVIDIA driver already installed and working.
- Matching kernel headers and build tools:
  `linux-headers-$(uname -r)`, `build-essential` (or distro equivalent).
- Root access for module loading and systemd installation.
- **No GPU clients** (desktop display manager, inference containers, etc.)
  during module reload/boot apply. The boot service stops common display
  managers and `nvidia-persistenced` before unloading `nvidia`.
- Secure Boot disabled, or kernel module signing configured for locally built
  modules.

Reference test environment: Linux 7.0-series kernel, NVIDIA 580.196.07,
P100 PCIe 16GB. Other driver versions may be incompatible; `vbios_patch`
validates the stock vBIOS table patterns before writing and refuses to patch
if they differ. Two RAM-vBIOS layouts are recognised and auto-detected by
their stock signatures: vBIOS `86.00.4D.00.01` (PCIR rev `0x85`) and
`86.00.41.00.06` (PCIR rev `0x84`).

## Install (plug and play)

```bash
git clone <this-repository-url> p100-overclock
cd p100-overclock
sudo ./scripts/install.sh
sudo reboot
```

`install.sh`:

1. Checks for a P100, the NVIDIA driver, kernel headers and build tools.
2. Builds `vbios_patch.ko` and `p100_hbm_pll.ko` for the running kernel.
3. Installs modules to `/usr/local/lib/p100-oc/`.
4. Writes `/etc/p100-oc.conf` (stable defaults: core 1556, HBM NDIV 60,
   810 MHz, 300 W).
5. Installs `/usr/local/sbin/p100-oc-boot.sh` and enables
   `p100-oc-boot.service`.
6. Requires a reboot to activate; it does **not** reload the live driver
   during installation.

Optional install flags (use with caution):

```bash
sudo ./scripts/install.sh --mem-ndiv 60 --power-w 300 --yes
```

Supported ranges in the installer are NDIV **53–62** and power **250–300 W**.
Core clock is intentionally fixed at 1556 MHz.

### Verify after reboot

```bash
nvidia-smi
systemctl status p100-oc-boot.service
sudo dmesg | grep -E 'vbios_patch|p100_hbm_pll'
```

Expected kernel log lines:

```text
vbios_patch: scaled VFE AVFS quadratic curve for 1556 MHz
vbios_patch: power limit set to 300 W
nvidia ...: HBMPLL write verified: ... NDIV=60 (~810 MHz)
```

`nvidia-smi` should report max/application SM clock **1556 MHz**, memory
**810 MHz**, and power limit **300 W**.

## Monitor

```bash
python3 scripts/p100-monitor.py --interval 1
```

The monitor prints SM/memory clocks, power, temperature, GPU/memory
utilization, throttle reasons, volatile ECC counters, and an **estimated**
HBM bandwidth (`utilization.memory % × theoretical bandwidth`). See
[docs/BENCHMARKS.md](docs/BENCHMARKS.md) for why the estimate can be much
lower than the theoretical peak during compute-bound prefill.

## Uninstall

```bash
sudo ./scripts/uninstall.sh
sudo reboot
```

This removes the service, boot script, config and modules. Reboot is what
restores the stock RAM-vBIOS and HBM PLL state; nothing is flashed to the GPU
BIOS.

## More documentation

- [How the overclock works](docs/HOW-IT-WORKS.md)
- [Benchmarks and experiments](docs/BENCHMARKS.md)
- [Risks, failure modes and recovery](docs/RISKS.md)

## License

MIT. See [LICENSE](LICENSE).
