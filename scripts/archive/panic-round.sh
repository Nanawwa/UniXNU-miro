#!/bin/bash
# One decisive round: boot the diag=1 image, let QUD refuse and panic with its
# full status on the GOP panic screen, then (after the one manual power-key
# return to fastboot) boot the reader and OCR the framebuffer out of /dev/mem.
#
# This needs NO new kernel code, NO USB enumeration, NO UFS log window and NO
# photographs. 08-usb-diag.patch already panics with phase/error/domain/...
# into the UEFI GOP framebuffer at 0xfc800000, which is reserved and survives
# the reset.
set -u
R=/root/k80pro-port
FB=/usr/bin/fastboot
LR=$R/linux-reader
log(){ echo "[$(date +%H:%M:%S)] $*"; }

# 1. boot
for i in $(seq 1 40); do timeout 2 $FB devices 2>/dev/null | grep -q fastboot && break; sleep 2; done
timeout 2 $FB devices 2>/dev/null | grep -q fastboot || { log "NO-FASTBOOT"; exit 2; }
timeout 20 $FB --set-active=a >/dev/null 2>&1
log "boot $(sha256sum $R/boot-auto.img | cut -c1-8)"
timeout 30 $FB boot $R/boot-auto.img 2>&1 | tail -1
T0=$(date +%s)

# 2. QUD refusal -> panic_spin_forever (wfe loop): USB stays empty, no reset.
#    Wait 40s so the panic screen is fully drawn, then wait for the user's
#    long-press to bring the phone back to fastboot.
log "panic screen is being drawn; USB will stay empty (expected)"
sleep 45
log "please long-press power 10s, then power+vol-down to fastboot"
for i in $(seq 1 120); do
  if timeout 2 $FB devices 2>/dev/null | grep -q fastboot; then
    log "FASTBOOT after $(( $(date +%s) - T0 ))s"; break
  fi
  sleep 3
done
timeout 2 $FB devices 2>/dev/null | grep -q fastboot || { log "NO-FASTBOOT (still panicking)"; exit 3; }

# 3. reader
timeout 10 $FB --set-active=b >/dev/null 2>&1
timeout 25 $FB flash dtbo_b "$LR/out/boot-miro-v33/dtbo.img" >/dev/null 2>&1
timeout 25 $FB boot "$LR/out/boot-miro-v32/boot.img" >/dev/null 2>&1
I=""
for i in $(seq 1 150); do
  for n in $(ls /sys/class/net 2>/dev/null); do case $n in enx*) I=$n;; esac; done
  [ -n "$I" ] && { ip link set "$I" up; ip addr replace 10.42.0.1/24 dev "$I" 2>/dev/null; break; }
  sleep 1
done
[ -n "$I" ] || { log "NO-NCM"; exit 5; }
log "reader iface $I"

# 4. OCR the panic screen
bash "$R/grab-panic-screen.sh" "$R/panic-$(date +%H%M%S)" | tee "$R/panic-result.txt"
log "done"
