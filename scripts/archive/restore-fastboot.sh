#!/bin/bash
# Run this on mini ONLY after the phone is visible in `fastboot devices`.
# It restores the stock dtbo_b and returns the active slot to A.
set -eu
FB=/usr/bin/fastboot
STOCK_DTBO=/root/k80pro-port/os4pkg/img/dtbo.img
[ -f "$STOCK_DTBO" ] || { echo "missing stock rollback image: $STOCK_DTBO" >&2; exit 1; }
echo "rollback sha256: $(sha256sum "$STOCK_DTBO" | awk '{print $1}')"
echo "device:"; timeout 8 "$FB" devices
echo "before:"; for v in current-slot slot-unbootable:a slot-unbootable:b; do timeout 8 "$FB" getvar "$v"; done
timeout 180 "$FB" flash dtbo_b "$STOCK_DTBO"
timeout 30 "$FB" --set-active=a
echo "after:"; for v in current-slot slot-unbootable:a slot-unbootable:b; do timeout 8 "$FB" getvar "$v"; done
echo "restore complete"
