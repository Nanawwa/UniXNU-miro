#!/bin/bash
# Restore Android on miro using the official OS3.0.305.0.WOMCNXM images, in the
# order flash_all.bat uses, but limited to the partitions this project touched:
# boot, init_boot, vendor_boot, dtbo, vbmeta, recovery, metadata, userdata, misc.
#
# Not touched on purpose: super/system/vendor (never written by this project),
# abl/xbl/tz/etc. (bootloader, flashing them is the one irreversible risk), and
# the device is never re-locked.
#
# userdata is re-flashed from the factory sparse image and metadata is erased
# first exactly as flash_all.bat does: our SHNGROOT root image overwrote the
# head of userdata, so the FBE keys no longer match and Android cannot decrypt
# unless both are rebuilt.
set -u
P=/root/k80pro-port/restore-os3/miro_images_OS3.0.305.0.WOMCNXM_16.0/images
FB=/usr/bin/fastboot
log(){ echo "[$(date +%H:%M:%S)] $*"; }

step(){
  local name="$1"; shift
  log "== $name"
  if "$@" 2>&1 | tail -2; then
    log "   ok"
  else
    log "   FAILED"
    return 1
  fi
}

log "device: $(timeout 8 $FB devices | head -1)"
timeout 8 $FB devices | grep -q fastboot || { log "NO-FASTBOOT"; exit 2; }

step "erase boot_ab"    $FB erase boot_ab    || exit 3
step "flash boot_ab"    $FB flash boot_ab    "$P/boot.img"       || exit 3
step "flash init_boot_ab"  $FB flash init_boot_ab  "$P/init_boot.img"   || exit 3
step "flash vendor_boot_ab" $FB flash vendor_boot_ab "$P/vendor_boot.img" || exit 3
step "flash dtbo_ab"    $FB flash dtbo_ab    "$P/dtbo.img"        || exit 3
step "flash vbmeta_ab"  $FB flash vbmeta_ab  "$P/vbmeta.img"      || exit 3
step "flash recovery_ab" $FB flash recovery_ab "$P/recovery.img"  || exit 3
step "erase metadata"   $FB erase metadata                        || exit 4
step "flash metadata"   $FB flash metadata   "$P/metadata.img"    || exit 4
step "flash userdata (1.7 GB sparse, slow)" $FB flash userdata "$P/userdata.img" || exit 4
step "flash misc"       $FB flash misc       "$P/misc.img"        || exit 4
step "set_active a"     $FB set_active a                          || exit 4

log "switching slot to a done; rebooting into Android"
$FB reboot 2>&1 | tail -1
log "restore complete"