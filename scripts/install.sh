#!/bin/bash
# Build and install the Tesla P100 overclock modules and boot service.
set -euo pipefail

REPO_DIR=$(cd "$(dirname "$0")/.." && pwd)
CORE_MHZ=1556
POWER_W=300
MEM_NDIV=60
ASSUME_YES=0

usage() {
    cat <<'EOF'
Usage: sudo ./scripts/install.sh [options]

Options:
  --mem-ndiv N    HBM PLL NDIV (53..62; default: 60 = 810 MHz)
  --power-w N     vBIOS power limit in watts (250 or 300; default: 300)
  --yes           Do not ask for confirmation
  -h, --help      Show this help

The core target is fixed at 1556 MHz (the only tested stable profile).
A reboot is required after installation.
EOF
}

while [ $# -gt 0 ]; do
    case "$1" in
        --mem-ndiv) MEM_NDIV="${2:?missing value}"; shift 2 ;;
        --power-w)  POWER_W="${2:?missing value}"; shift 2 ;;
        --yes)      ASSUME_YES=1; shift ;;
        -h|--help)  usage; exit 0 ;;
        *) echo "Unknown option: $1" >&2; usage >&2; exit 2 ;;
    esac
done

if [ "$(id -u)" -ne 0 ]; then
    echo "Run as root: sudo $0 $*" >&2
    exit 1
fi

case "$MEM_NDIV" in
    53|56|57|58|59|60|61|62) ;;
    *) echo "Unsupported --mem-ndiv $MEM_NDIV (allowed: 53 56 57 58 59 60 61 62)" >&2; exit 2 ;;
esac
case "$POWER_W" in
    250|300) ;;
    *) echo "Unsupported --power-w $POWER_W (allowed: 250 300)" >&2; exit 2 ;;
esac

MEM_CLK=$(( MEM_NDIV * 27 / 2 ))

for tool in nvidia-smi make gcc awk; do
    command -v "$tool" >/dev/null 2>&1 || { echo "Missing required tool: $tool" >&2; exit 1; }
done

if ! nvidia-smi -L 2>/dev/null | grep -qi 'P100'; then
    echo "No Tesla P100 found by nvidia-smi. Refusing to install." >&2
    exit 1
fi

KREL=$(uname -r)
KDIR="/lib/modules/$KREL/build"
if [ ! -f "$KDIR/Makefile" ]; then
    echo "Kernel headers for $KREL not found at $KDIR." >&2
    echo "Install linux-headers-$KREL (or your distro equivalent) and retry." >&2
    exit 1
fi

cat <<EOF
About to install Tesla P100 overclock:
  Core target : 1556 MHz (fixed)
  HBM          : NDIV $MEM_NDIV (~$MEM_CLK MHz)
  Power limit  : $POWER_W W
  Kernel       : $KREL

This is unsupported overclocking and can damage the GPU or hang the machine.
The changes are volatile (reboot restores stock clocks), but ECC/hardware
damage from running out-of-spec is not reversible. See docs/RISKS.md.
EOF

if [ "$ASSUME_YES" -ne 1 ]; then
    reply=""
    read -r -p "Type 'yes' to continue: " reply || true
    if [ "$reply" != "yes" ]; then
        echo "Aborted."
        exit 1
    fi
fi

BUILD_DIR=$(mktemp -d)
trap 'rm -rf "$BUILD_DIR"' EXIT
cp "$REPO_DIR/src/vbios_patch.c" "$REPO_DIR/src/p100_hbm_pll.c" "$REPO_DIR/Makefile" "$BUILD_DIR/"

echo "Building kernel modules for $KREL ..."
make -C "$KDIR" M="$BUILD_DIR" modules

install -d -m 755 /usr/local/lib/p100-oc
install -m 644 "$BUILD_DIR/vbios_patch.ko" /usr/local/lib/p100-oc/vbios_patch.ko
install -m 644 "$BUILD_DIR/p100_hbm_pll.ko" /usr/local/lib/p100-oc/p100_hbm_pll.ko

cat > /etc/p100-oc.conf <<EOF
# Tesla P100 overclock configuration (read by p100-oc-boot.service).
CORE_MHZ="$CORE_MHZ"
POWER_W="$POWER_W"
MEM_NDIV="$MEM_NDIV"
MEM_CLK="$MEM_CLK"
# Auto-detect the first P100 by default. Set e.g. GPU_BDF="0000:04:00.0" to pin it.
GPU_BDF=""
EOF
chmod 644 /etc/p100-oc.conf

install -m 755 "$REPO_DIR/scripts/p100-oc-boot.sh" /usr/local/sbin/p100-oc-boot.sh
install -m 644 "$REPO_DIR/systemd/p100-oc-boot.service" /etc/systemd/system/p100-oc-boot.service

systemctl daemon-reload
systemctl enable p100-oc-boot.service >/dev/null

echo
echo "Installed. Reboot to apply the overclock:"
echo "  sudo reboot"
echo
echo "After reboot check:"
echo "  nvidia-smi"
echo "  systemctl status p100-oc-boot.service"
echo "  sudo dmesg | grep -E 'vbios_patch|p100_hbm_pll'"
echo
echo "Uninstall with: sudo $REPO_DIR/scripts/uninstall.sh && sudo reboot"
