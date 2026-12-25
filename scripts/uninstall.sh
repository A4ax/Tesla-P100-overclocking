#!/bin/bash
# Remove the Tesla P100 overclock service, modules and configuration.
set -u

if [ "$(id -u)" -ne 0 ]; then
    echo "Run as root: sudo $0" >&2
    exit 1
fi

systemctl disable --now p100-oc-boot.service 2>/dev/null || true
rm -f /etc/systemd/system/p100-oc-boot.service
systemctl daemon-reload 2>/dev/null || true

rm -f /usr/local/sbin/p100-oc-boot.sh
rm -rf /usr/local/lib/p100-oc
rm -f /etc/p100-oc.conf

modprobe -r p100_hbm_pll 2>/dev/null || rmmod p100_hbm_pll 2>/dev/null || true
modprobe -r vbios_patch 2>/dev/null || rmmod vbios_patch 2>/dev/null || true

echo "Removed the P100 overclock service, modules and config."
echo "Reboot to clear the volatile RAM-vBIOS and HBM PLL settings: sudo reboot"
