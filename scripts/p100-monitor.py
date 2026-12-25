#!/usr/bin/env python3
"""Read-only P100 telemetry monitor (no dependencies outside Python stdlib)."""

import argparse
import subprocess
import sys
import time
from datetime import datetime


FIELDS = [
    "name",
    "pci.bus_id",
    "clocks.sm",
    "clocks.mem",
    "power.draw",
    "power.limit",
    "temperature.gpu",
    "utilization.gpu",
    "utilization.memory",
    "clocks_throttle_reasons.active",
    "ecc.errors.corrected.volatile.total",
    "ecc.errors.uncorrected.volatile.total",
]


def query(bdf: str):
    cmd = ["nvidia-smi"]
    if bdf:
        cmd += ["-i", bdf]
    cmd += ["--query-gpu=" + ",".join(FIELDS), "--format=csv,noheader,nounits"]
    out = subprocess.check_output(cmd, text=True, timeout=3, stderr=subprocess.DEVNULL)
    for line in out.splitlines():
        parts = [p.strip() for p in line.split(",")]
        if len(parts) != len(FIELDS):
            continue
        row = dict(zip(FIELDS, parts))
        if "p100" in row["name"].lower():
            return row
    return None


def number(row, name):
    try:
        return float(row[name])
    except (ValueError, KeyError):
        return None


def main():
    ap = argparse.ArgumentParser(description="Monitor Tesla P100 clocks, thermals, ECC and bandwidth.")
    ap.add_argument("-i", "--interval", type=float, default=1.0, help="seconds between samples (default: 1.0)")
    ap.add_argument("--bdf", default="", help="optional PCI bus id, e.g. 0000:04:00.0")
    ap.add_argument("--once", action="store_true", help="print one sample and exit")
    ap.add_argument("--csv", action="store_true", help="CSV output")
    args = ap.parse_args()

    if args.csv:
        print("time,pci,sm_mhz,mem_mhz,power_w,power_limit_w,temp_c,gpu_util_pct,mem_util_pct,"
              "hbm_theory_gbs,hbm_est_gbs,throttle,ecc_corrected,ecc_uncorrected")
    try:
        while True:
            try:
                row = query(args.bdf)
            except Exception as exc:
                print(f"error: {exc}", file=sys.stderr)
                if args.once:
                    return 1
                time.sleep(max(args.interval, 0.5))
                continue

            if row is None:
                print("error: no Tesla P100 found", file=sys.stderr)
                if args.once:
                    return 1
                time.sleep(max(args.interval, 0.5))
                continue

            mem_mhz = number(row, "clocks.mem") or 0.0
            mem_util = number(row, "utilization.memory") or 0.0
            hbm_theory = 1.024 * mem_mhz
            hbm_est = hbm_theory * mem_util / 100.0
            now = datetime.now().isoformat(timespec="seconds")

            if args.csv:
                print(",".join([
                    now,
                    row["pci.bus_id"],
                    row["clocks.sm"],
                    row["clocks.mem"],
                    row["power.draw"],
                    row["power.limit"],
                    row["temperature.gpu"],
                    row["utilization.gpu"],
                    row["utilization.memory"],
                    f"{hbm_theory:.1f}",
                    f"{hbm_est:.1f}",
                    row["clocks_throttle_reasons.active"],
                    row["ecc.errors.corrected.volatile.total"],
                    row["ecc.errors.uncorrected.volatile.total"],
                ]), flush=True)
            else:
                print(
                    f"{now} | {row['pci.bus_id']} | SM {row['clocks.sm']} MHz | "
                    f"HBM {row['clocks.mem']} MHz | power {row['power.draw']}/{row['power.limit']} W | "
                    f"temp {row['temperature.gpu']} C | util GPU {row['utilization.gpu']}% "
                    f"mem {row['utilization.memory']}% | HBM theory {hbm_theory:.1f} GB/s "
                    f"est {hbm_est:.1f} GB/s | throttle {row['clocks_throttle_reasons.active']} | "
                    f"ECC {row['ecc.errors.corrected.volatile.total']}/"
                    f"{row['ecc.errors.uncorrected.volatile.total']} (corr/uncorr volatile)",
                    flush=True,
                )

            if args.once:
                return 0
            time.sleep(max(args.interval, 0.1))
    except KeyboardInterrupt:
        return 0


if __name__ == "__main__":
    raise SystemExit(main())
