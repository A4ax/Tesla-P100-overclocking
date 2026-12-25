#!/bin/bash
# Boot-time Tesla P100 RAM-vBIOS + HBM PLL overclock.
# All changes are volatile; reboot restores stock driver/vBIOS state.
set -u

CONF="${P100_OC_CONF:-/etc/p100-oc.conf}"
[ -r "$CONF" ] && . "$CONF"

CORE_MHZ="${CORE_MHZ:-1556}"
POWER_W="${POWER_W:-300}"
MEM_NDIV="${MEM_NDIV:-60}"
MEM_CLK="${MEM_CLK:-810}"
GPU_BDF="${GPU_BDF:-}"
LIBDIR="${LIBDIR:-/usr/local/lib/p100-oc}"
MOD="$LIBDIR/vbios_patch.ko"
HBM="$LIBDIR/p100_hbm_pll.ko"

log() { echo "p100-oc-boot: $*" >&2; }

case "$CORE_MHZ" in 1556) ;; *) log "refusing unsupported CORE_MHZ=$CORE_MHZ (only 1556 is tested)"; exit 1;; esac
case "$POWER_W" in 250|300) ;; *) log "refusing POWER_W=$POWER_W (supported: 250, 300)"; exit 1;; esac
case "$MEM_NDIV" in 53|56|57|58|59|60|61|62) ;; *) log "refusing MEM_NDIV=$MEM_NDIV (supported: 53..62)"; exit 1;; esac
case "$MEM_CLK" in ''|*[!0-9]*) log "invalid MEM_CLK"; exit 1;; esac

[ -f "$MOD" ] || { log "missing $MOD"; exit 1; }
[ -f "$HBM" ] || { log "missing $HBM"; exit 1; }
command -v nvidia-smi >/dev/null 2>&1 || { log "nvidia-smi not available"; exit 1; }

systemctl stop gdm.service gdm3.service display-manager.service \
    nvidia-persistenced.service nvidia-cdi-refresh.service \
    nvidia-cdi-refresh.path 2>/dev/null || true
pkill -9 -x gnome-shell 2>/dev/null || true
pkill -9 -x nvidia-persistenced 2>/dev/null || true
sleep 1

rmmod p100_hbm_pll 2>/dev/null || true
rmmod vbios_patch 2>/dev/null || true
for pass in 1 2 3; do
    for m in nvidia_drm nvidia_modeset nvidia_uvm nvidia; do
        modprobe -r "$m" 2>/dev/null || true
    done
    lsmod | grep -q '^nvidia ' || break
    sleep 1
done
if lsmod | grep -q '^nvidia '; then
    log "nvidia driver still in use; leaving card at stock clocks"
    exit 1
fi

modprobe nvidia || exit 1
insmod "$MOD" patch_clock="$CORE_MHZ" power_w="$POWER_W" mem_ndiv="$MEM_NDIV" || exit 1
nvidia-smi -L >/dev/null 2>&1 || true

if [ -z "$GPU_BDF" ]; then
    GPU_BDF=$(nvidia-smi --query-gpu=name,pci.bus_id --format=csv,noheader 2>/dev/null \
        | awk -F', ' 'tolower($1) ~ /p100/ {print $2; exit}')
fi
if [ -z "$GPU_BDF" ]; then
    log "no Tesla P100 found by nvidia-smi"
    exit 1
fi
log "target GPU: $GPU_BDF (${CORE_MHZ} MHz core, HBM NDIV ${MEM_NDIV} = ${MEM_CLK} MHz, ${POWER_W} W)"

nvidia-smi -i "$GPU_BDF" -pm 1 >/dev/null 2>&1 || true

HBM_OK=0
if [ "$MEM_NDIV" -gt 0 ] && [ -f "$HBM" ]; then
    if insmod "$HBM" mem_ndiv="$MEM_NDIV" allow_write=1; then
        rmmod p100_hbm_pll 2>/dev/null || true
        HBM_OK=1
    else
        log "HBM PLL write failed; the module attempted its own rollback"
    fi
fi

if [ "$HBM_OK" -eq 1 ]; then
    # Refresh driver telemetry/application clocks after the live PLL write.
    rmmod vbios_patch 2>/dev/null || true
    for pass in 1 2 3; do
        for m in nvidia_drm nvidia_modeset nvidia_uvm nvidia; do
            modprobe -r "$m" 2>/dev/null || true
        done
        lsmod | grep -q '^nvidia ' || break
        sleep 1
    done
    if ! lsmod | grep -q '^nvidia '; then
        modprobe nvidia || exit 1
        insmod "$MOD" patch_clock="$CORE_MHZ" power_w="$POWER_W" mem_ndiv="$MEM_NDIV" || exit 1
        nvidia-smi -L >/dev/null 2>&1 || true
        nvidia-smi -i "$GPU_BDF" -pm 1 >/dev/null 2>&1 || true
    fi
fi

if [ "$HBM_OK" -eq 1 ]; then
    if ! nvidia-smi -i "$GPU_BDF" -ac "$MEM_CLK","$CORE_MHZ" 2>&1; then
        log "failed to set application clocks ${MEM_CLK}/${CORE_MHZ}"
    fi
else
    log "HBM PLL was not applied; skipping application-clock memory lock"
fi

nvidia-smi -i "$GPU_BDF" --query-gpu=name,pci.bus_id,clocks.sm,clocks.mem,power.limit,power.max_limit --format=csv,noheader 2>/dev/null || true
exit 0
