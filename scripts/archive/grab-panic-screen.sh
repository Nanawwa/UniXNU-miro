#!/bin/bash
# Read the GOP framebuffer straight out of /dev/mem on the Linux reader and
# OCR it. The QUD refusal (08-usb-diag.patch) panics with its full status
# printed on the panic screen, which XNU draws into the UEFI GOP framebuffer at
# physical 0xfc800000. That splash region is reserved (0x2b00000) and survives
# the reset, so no USB, UFS, network or photographs are needed.
#
# Usage: bash grab-panic-screen.sh [output-prefix]
set -u
R=/root/k80pro-port
KEY=$R/linux-reader/out/reader-ssh-ed25519
SSH="ssh -i $KEY -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o BatchMode=yes -o LogLevel=ERROR -o ConnectTimeout=8 root@10.42.0.2"
PREFIX=${1:-$R/panic-screen}
FB_MIB=4040            # 0xfc800000 / 1MiB
FB_COUNT=13            # 0xC38E80 bytes, rounded up
W=1200
H=2670
STRIDE=4800            # 0x12c0 bytes, a8r8g8b8 => 1200 px
log(){ echo "[$(date +%H:%M:%S)] $*"; }

log "waiting for reader ssh"
for i in $(seq 1 60); do $SSH 'echo UP' >/dev/null 2>&1 && break; sleep 2; done

log "dumping framebuffer (skip=${FB_MIB}MiB count=${FB_COUNT}MiB)"
$SSH "dd if=/dev/mem of=/run/fb.raw bs=1M skip=$FB_MIB count=$FB_COUNT status=none" || exit 3
$SSH 'cat /run/fb.raw' > "$PREFIX.raw" || exit 4
log "raw $(stat -c%s "$PREFIX.raw") bytes"

# a8r8g8b8 little-endian -> BGRA for PIL; crop to W x H from stride.
python3 - "$PREFIX.raw" "$PREFIX.png" <<'PY' || exit 5
import sys
from PIL import Image
src, dst = sys.argv[1], sys.argv[2]
W, H, STRIDE = 1200, 2670, 4800
data = open(src, "rb").read()
rows = []
for y in range(H):
    off = y * STRIDE
    row = data[off:off + W * 4]
    if len(row) < W * 4:
        break
    # a8r8g8b8 stored little-endian: bytes are B,G,R,A -> convert to RGB
    px = bytearray(W * 3)
    for x in range(W):
        b, g, r, a = row[x*4], row[x*4+1], row[x*4+2], row[x*4+3]
        px[x*3], px[x*3+1], px[x*3+2] = r, g, b
    rows.append(bytes(px))
if not rows:
    raise SystemExit("no complete rows")
im = Image.frombytes("RGB", (W, len(rows)), b"".join(rows))
im.save(dst)
print("saved", dst, im.size)
PY

log "OCR"
tesseract "$PREFIX.png" "$PREFIX.txt" 2>/dev/null || exit 6
echo "--- OCR TEXT ---"
cat "$PREFIX.txt"
echo "--- grep QUD/panic ---"
grep -iE 'QCOM|USB|REFUSED|panic|error|phase|domain|vbus|phy|checkpoint|dyld|launchd' "$PREFIX.txt" | head -30 || true
log "done: $PREFIX.png / $PREFIX.txt"
