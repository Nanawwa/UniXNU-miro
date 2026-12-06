#!/bin/bash
# One deterministic miro round: boot the current image, let XNU run until it
# resets itself, read the log reserve via the Linux reader, then return to
# fastboot on its own. No power button, no handwritten commands per round.
#
# Layout facts (measured on the reader):
#   userdata = sda34, 1003954120 x 512-byte sectors
#   log reserve = last 65536 sectors (32 MiB), head at SKIP
#   MIRSTAM magic "MIROSTAM" is written by NativeUfs::writeBootStamp(2) at
#     4096-byte LBA 125486073 == SKIP/8.
# The reader writes bootonce-bootloader into misc and reboots with busybox,
# which ABL honours; sysrq-trigger does not and powers the phone off.
set -u
R=/root/k80pro-port
LR=$R/linux-reader
KEY=$LR/out/reader-ssh-ed25519
SSH="ssh -i $KEY -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o BatchMode=yes -o LogLevel=ERROR -o ConnectTimeout=8 root@10.42.0.2"
FB=/usr/bin/fastboot

log(){ echo "[$(date +%H:%M:%S)] $*"; }

# --- 1. boot -----------------------------------------------------------------
for i in $(seq 1 40); do
  timeout 2 $FB devices 2>/dev/null | grep -q fastboot && break
  sleep 2
done
timeout 2 $FB devices 2>/dev/null | grep -q fastboot || { log "NO-FASTBOOT (power button needed)"; exit 2; }
timeout 20 $FB --set-active=a >/dev/null 2>&1
timeout 30 $FB flash misc "$R/misc-bootonce.img" >/dev/null 2>&1
log "boot $(sha256sum "$R/boot-auto.img" | cut -c1-8)"
timeout 30 $FB boot "$R/boot-auto.img" 2>&1 | tail -1
T0=$(date +%s)

# --- 2. wait for XNU to reset ------------------------------------------------
for i in $(seq 1 80); do
  d=$(lsusb | grep -oE '18d1:4e11|18d1:d00d' | head -1)
  [ -n "$d" ] && { log "reset after $(( $(date +%s) - T0 ))s -> $d"; break; }
  sleep 5
done

# --- 3. into the reader ------------------------------------------------------
for i in $(seq 1 20); do
  timeout 2 adb devices 2>/dev/null | grep -q recovery && { timeout 8 adb reboot bootloader >/dev/null 2>&1; break; }
  sleep 1
done
for i in $(seq 1 40); do
  timeout 2 $FB devices 2>/dev/null | grep -q fastboot && break
  sleep 2
done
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
for i in $(seq 1 30); do
  $SSH 'echo READY' >/dev/null 2>&1 && break
  sleep 2
done

# --- 4. read the log reserve head -------------------------------------------
$SSH 'SZ=$(blockdev --getsz /dev/sda34); SK=$((SZ-65536));
      echo "== STAMP (MIRSTAM = kernel reached hostBringUp+write) ==";
      dd if=/dev/sda34 bs=4096 skip=$((SK/8)) count=2 status=none | od -An -tx1 | head -2;
      echo "== WINDOW HEAD (MIROLOG2 + boot_id) ==";
      dd if=/dev/sda34 bs=512 skip=$SK count=1 status=none | od -An -tx1 | head -2;
      echo "== DIAG (MIRODIAG) ==";
      dd if=/dev/sda34 bs=4096 skip=$((SK/8)) count=16 status=none | strings -t d | grep -m4 -E "MIRODIAG|MIRSTAM|startRoot ok|round=" || echo none'
# Persist just the reserve head, then print the plain-language verdict.
$SSH 'dd if=/dev/sda34 bs=512 skip=$(( $(blockdev --getsz /dev/sda34) - 65536 )) count=256 status=none' \
    > "$LR/out/stamp-r1.bin" 2>/dev/null
python3 "$R/read-stamp.py" "$LR/out/stamp-r1.bin" | tee -a "$R/round-verdict.log"

# --- 5. arm fastboot and reboot (never sysrq) --------------------------------
$SSH 'M=$(for b in /sys/class/block/*; do grep -qx PARTNAME=misc $b/uevent 2>/dev/null && basename $b; done | head -1);
      [ -n "$M" ] && printf "bootonce-bootloader" | dd of=/dev/$M bs=1 conv=notrunc status=none;
      sync; busybox reboot -f' >/dev/null 2>&1 || true
log "round done, waiting for fastboot"
for i in $(seq 1 40); do
  timeout 2 $FB devices 2>/dev/null | grep -q fastboot && { log "FASTBOOT READY"; exit 0; }
  sleep 2
done
exit 0
