# QcomXnuUsbDebug port to SM8750: findings and staged plan

Companion to `usb-debug-console-resources.md` (raw hardware values). This file
records what the upstream component actually needs, what we verified, and the
staged plan -- including the one step that can brick the board if a guessed
offset is wrong.

## 1. What the component is, and what it is not

Upstream source: `https://github.com/FFT-infra/QcomXnuUsbDebug`, commit
`18bcc385bc0c97ff38343a83040f19711392867b` (pinned by alioth `feeds.toml:22-27`).

**It is not an IOKit driver and does not use Apple's USB kexts.** It:

* maps three register windows at compile-time constants (`ml_io_map`), reading
  **no device tree at all** -- grep of the adapter layer finds zero DT reads;
* builds its own private SMMU stage-1 domain (3-page tables, 32 KiB arena) and
  programs qsmmu-v500 registers directly, rather than going through an IOMMU
  framework;
* speaks CDC-ACM over DWC3 and exposes `qcom_usb_debug_write()` as a plain C
  sink that any kernel code can call.

Consequence for us: **no ADT or DTS work is needed.** All hardware knowledge
lives in one `soc/<Name>.h` of roughly 100 lines.

## 2. Output hook: two layers, not one

`printf`/`IOLog` reach the console through `console_write` -> `_cnputs`.
`kprintf` goes through `_doprnt_log(..., PE_kputc, ...)` and **bypasses
`_cnputs`**. The upstream patches therefore tee in both places and guard against
double output:

| File | What it does |
| --- | --- |
| `osfmk/console/serial_console.c` | tee in `_cnputs` **before** `if (disableConsoleOutput) return;` |
| `pexpert/arm/pe_kprintf.c` | `PE_kputc` replacement + `_doprnt_log` putc argument |
| `osfmk/kern/printf.c` | re-entry guards so the sink's own printing is not re-teed |
| `osfmk/kern/debug.c` | `panic_prepare()` / `panic_drain()` -- the only path that survives a hang |
| `osfmk/console/serial_general.c` | short-circuit `SERIALMODE_SYNCDRAIN` so newline-free messages are not truncated |

Also relevant: stock `DEVELOPMENT` kernels leave `disable_kprintf_output = true`;
only `-enable_kprintf_spam` clears it. Upstream's patch defers the decision until
the sink is ready, then restores the caller's intent.

**Hard constraint inherited from upstream:** `qcom_usb_debug_write()` must not be
called while holding VM/VFS locks -- it may poll and sleep. Locked contexts must
use `qcom_usb_debug_enqueue()` (CPU backlog only).

## 3. Verified against this board

| Claim | Status |
| --- | --- |
| XNU revision matches upstream | **yes** -- both are `xnu-10063.141.1` (`d8b80295`), so upstream's `patches/darwin23/` target our tree |
| DWC3 core at `0xa600000`, window `0x100000` | confirmed from vendor DT; core regs are `0xd93c`, fits |
| DWC3 IRQ | GIC SPI 133 (`<0 0x85 4>`) |
| apps SMMU is qsmmu-v500 | yes, `@0x15000000`, 3-level tables, `#iommu-cells=2` |
| USB SID | **`0x40`** (alioth uses `0`, so this is a profile difference, not a bug) |
| `QUD_DMA_IOVA 0x90000000` usable | **yes** -- the vendor DT's own `dwc3_mem_region` has `iommu-addresses` covering `0x0-0x90000000` and `0xf0000000+`, so `0x90000000` sits inside a vendor-reserved window |
| GCC window | `0x100000`, size `0x1f4200` (upstream SM8550 uses `0x1f0000`; take the larger) |
| **GDSCR offset** | **`+0x39004`** -- vendor DT has `qcom,gdsc@139004` named `gcc_usb30_prim_gdsc` with `qcom,support-cfg-gdscr` and `qcom,retain-regs`. Relative to GCC base that is `0x39004`, **identical to SM8550`s `0x39000/0x39004`**. So use the CFG_GDSCR `POWER_UP_COMPLETE(bit16)` path and do **not** define `QUD_GDSC_POWER_BIT_LEGACY` |
| UEFI leaves DWC3 in device mode | **the DXE list says yes**: `uefi-miro/Platforms/Xiaomi/miroPkg/Include/DXE.inc` (included by `miro.fdf:83`) builds `UsbPwrCtrlDxe` (84), **`UsbfnDwc3Dxe` (87)**, `UsbDeviceDxe` (96), `UsbConfigDxe` (97), `UsbInitDxe` (98), `UCDxe` (99). This is the same Qualcomm device-mode stack alioth relies on |
| `QUD_PSCI_SMC_RESET` | our timed-reset thread already proves SMCCC SYSTEM_RESET returns to fastboot, but **start with 0** per upstream guidance and enable only after the log path works |

## 4. Still unknown -- and the dangerous one

| Value | Why it is unknown | Risk |
| --- | --- | --- |
| **QSCRATCH `HS_PHY_CTRL` offset** | SM8250 and SM8550 both happen to use `0xf8810` (wrapper `+0x10`). **Our vendor DT has no separate wrapper node** -- `ssusb@a600000` only declares `core_base` and `tcsr_dyn_en_dis (0x1fc6000)`. The offset is not a DT property anywhere. | **HIGHEST.** `acquire_vbus()` *writes* `bit20|bit28` there. If `0xa600000+0xf8810` is not QSCRATCH on SM8750, we write into an unrelated register -- possible bus hang or role flip. **This is the only step that can make things worse than they are.** |
| USB CBCR offsets (5 of them) | DT gives clock names only, never `halt_reg`. SM8250 uses `0xf010 0xf018 0xf01c 0xf054 0xf058`; SM8550 uses another set; SM8750 is a third. | Low **if read-only**: the qualify step only *reads* CLK_OFF. A wrong read gives a false "clock off" verdict, not damage. |
| Whether firmware left live SMR on SID `0x40` | Device-specific runtime state. | Medium: upstream's domain scan *refuses* when a live translation exists rather than stealing it, so worst case is a clean refusal we can read from the status line. |

## 5. Staged plan (each stage has its own exit criterion)

**Stage 0 -- read-only probe first, no writes.** Port
`QcomUsbInspectInherited()` only, print `QCOM USB PROBE core=… gdscr=… gdsc=…
smr=… dscr=…` to our existing oops log channel. Do **not** call
`acquire_vbus()`, do **not** install the domain, do **not** start DWC3. Exit
criterion: we see the probe output, which by itself proves (a) the kernel maps
`0xa600000` and `0x100000` fine, (b) what state the firmware handed us, (c)
whether our GDSCR offset reads sensibly.

**Stage 1 -- add `soc/Sm8750.h`** with everything from
`usb-debug-console-resources.md`, `QUD_PSCI_SMC_RESET 0`, and CBCR checks
disabled (unknown offsets must not produce false refusals).

**Stage 2 -- wire the build**: component catalog entry, `--soc soc/Sm8750.h`,
archive into the kernel, and the two XNU patch series entries placed **after**
`zzz-boot-progress.patch` (its hunks use boot_progress lines as context).

**Stage 3 -- first live run, GB-scale goal**: get the single line
`QCOM USB WORKER active cpu=N period_ms=5 buffer=...` on the *existing* oops
channel. Only then does the USB tty matter.

**Stage 4 -- host reader**: small Linux script for `/dev/ttyACM*` matching
VID:PID `1209:316d` or serial `QcomXnuUsbDebug`. Note upstream's trap: the port
does **not** re-enumerate, so the reader must already be open before the boot
starts.

**Stage 5 -- optional control channel** (`qcom-usb-ctl=1`, `REBOOT`), last,
because it needs `QUD_PSCI_SMC_RESET` and a correct no-hook path.

## 6. Why this matters for the current blocker

The board currently hangs right after `DARWINBOOT: inputs validated; exiting
boot services`, with no `Darwin Kernel Version` line, no USB, and therefore
nothing on the oops channel either (the flush lives in the kernel). A working
CDC-ACM sink installed at `PE_init_kprintf()` time would have carried whatever
happened next. Stage 0's read-only probe is worth doing even if the full
component never lands, because it is the only way to see inside that window.
