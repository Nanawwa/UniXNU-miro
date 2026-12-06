# Final project status — archived 2026-12-07

> **This project is abandoned.** The final state is archived here so the
> hard-won conclusions are not lost. No further bring-up work is planned.
> The phone's Android `/data` was destroyed by earlier experiments and the
> build host copy has been deleted; see "State at handoff" below.

## What actually works

- The SM8750 (Redmi K80 Pro, codename `miro`) port boots XNU from
  `fastboot boot`: Mu-Silicium UEFI -> DarwinBoot -> XNU -> UFS root ->
  `launchd`. Images live in RAM; nothing is flashed permanently.
- The iPadOS 17.7.11 (21H461) kernel reaches **full userspace**:
  UFS three-volume mount + the complete `launchd` boot task set +
  `amfid` / `tccd` / `utun0` were observed (11-10 baseline, kernel `550eb406`).
- The Linux reader on the same phone has a **working USB NCM channel**
  (`18d1:d001`, `02:66:77:88:99:aa`, UDP 6666 netconsole). It was the
  only reliable logging path.

## The real blocker (do not re-litigate)

`dyld` cannot map the dyld shared cache, so execve of the first user
process fails and userspace stops right after `launchd`. Observed errors
evolved `DYLD` -> `EXEC` / `BAD_MACHO`; `dyldsuffix=bringup` made the
`libSystem` error disappear but that file was not a valid Mach-O.
`vm_shared_region_start_address()` fails on every exec. The cache files
are under `Caches/` (mask bit 3) while dyld expects
`System/Library/dyld/` (bit 4); ignition default and double-slash
`//System/...` were corrected in the patches.

## The single biggest debugging lesson (11-16 correction)

**The log channel was never broken. It was turned off by our own
experiments.** `qcom-usb-diag=1` makes QUD initialization failure call
`panic()` very early in `PE_init_kprintf`, before `boot_log_start()`
(which only runs in `load_init_program()`, `kern_exec.c:8639`). The panic
window therefore never updated; we misread a constant `boot_id` as
"logging hardware failure" and spent dozens of rounds "fixing" window,
ring, oops, geometry and framebuffer paths that were never broken.

The 11-10 run **without** diag panic wrote 110 rounds of real logs to
the window and reached `launchd`. Those dyld conclusions were valid;
they were wrongly retracted on 11-13 based on stale logs and have since
been restored as the true mainline.

## QUD / USB debug console — dead end on this chip

- We vendored `qcomusb-ref`, an **upstream module that is itself not
  real-device validated**; SM8750 references (hummer) only reached M0
  (compile-only). Nobody has made CDC-ACM QUD work on SM8750.
- Minimal change tried (kernel `842e5488`): comment out
  `QUD_EUSB2_PHY_BASE` in `qcomusb-ref/soc/Sm8750.h` so all M31 PHY
  prepare code is compiled out and `acquire_vbus()` takes the pure
  inherited-state branch (`QSCRATCH==0`). `QUD_GCC_CBCR_OFFSETS`
  aligned to the real 5 clocks. Result: USB bus stayed completely
  silent — `usbmon` captured **0 URBs**, DWC3 never entered device mode.
- `qcom-usb-diag=1` -> panic early; `=2` -> ~60 s recovery then ABL
  loop; `=101` -> no reset. Behaviour inconsistent -> init likely never
  reached. Conclusion: **stop patching an unvalidated module**; this
  path is not worth more time.
- QUD reset loop exhausted the battery: the PSCI reset works, but the
  reset landed in Android, whose `/data` is occupied by the SHNGROOT
  root image, so it kept rebooting. Fix developed (kernel `550eb406`):
  ported sheng's `BootReset` into `package/MiroBootReset.c` — write the
  PMIC SDAM reboot-reason cell once so **every subsequent reset lands
  in fastboot**, plus `qcom_usb_probe_early()` and `platform_smc_reset()`
  hooks. Static validation passed; not validated on device.

## Kernel / firmware facts worth keeping

- Same-SoC public reference to copy from: `2426120557/UniXNU-hummer`
  (OnePlus Ace 5 Pro, SM8750); `docs/usb-cdc-port.md` verifies every
  register against a Linux tree. Authoritative register source:
  `linux-reader/linux-piano/` (full SM8750 Linux tree).
- Hardware addresses: DWC3 `0x0a600000`, M31 eUSB2 PHY `0x088e3000`,
  GCC `0x00100000`, SMMU `0x15000000`, SID `0x40`, GDSC `0x39004`
  (CFG_GDSCR bit16, not legacy bit31).
- **Four trees must all be renamed** or nothing boots: device repo,
  UEFI fork, reader repo, and the UniXNU base repo. The l36 failure was
  `UniXNURamDiskDxe.c:439` `ESP_LABEL "MIROESP"` (7 chars) vs the
  fixed 8-byte BPB comparison — must be `"MIROESP "` (trailing space)
  plus `STATIC_ASSERT(sizeof(ESP_LABEL)-1 == 8)`. Firmware volumes are
  LZMA-compressed; `strings` on the FD shows nothing — decompress with
  `uefi_firmware` first.
- Boot DTB must be `uefi-miro/Resources/DTBs/miro.dtb` (hash
  `b4b7d763`), not the compiled `hardware.dtb` board fragment.
- `bootargs` of note: `miro-autoreset=300`, `boot-progress=2`,
  `qcom-usb-debug=1`, `miro-dyld-ignition=1`, `miro-dyld-verbose=1`.
  Do **not** re-add `qcom-usb-diag=1`.
- Build requires the three steps kernel -> payload -> bootimg with
  explicit `-D`; payload needs the trust cache and the 8 GiB Data seed;
  `CONFIG_XNU_OWNER_CACHE_STARTUP=y` is mandatory. Keep `.config` in
  sync with `defconfig` (a past `BOOT_PROGRESS=y` drift was a real
  regression).

## Damage / state at handoff

- Android was made unbootable by the experiments: `bootwipe` cleared
  boot headers, `dtbo_b` was overwritten, and the root image was written
  at the start of `userdata`, destroying FBE keys. A stock OS3 package
  existed at `D:\抢救文件\Desktop\bl\80p\` on the Windows laptop for
  restoration. This was accepted as a known cost of running XNU.
- Final kernel `550eb406` (image `boot-auto.img`) is the most complete
  build; it has the config drift fixed and the diag panic removed.
- The mini build host (`/root/k80pro-port`, ~70 GB) and the Windows
  workspace scratch files have been deleted after archiving; the ZCode
  memory notes remain as the detailed blow-by-blow record.

## Repos

- `Nanawwa/UniXNU-miro` — device port (this repo).
- `Nanawwa/UniXNU-miro-linux` — Linux reader / NCM / oops parser.
- `Nanawwa/UniXNU` — fork of upstream with board/arm64 bring-up patches.
- `Nanawwa/UniXNU-dada2` — private historical archive; do not link.
