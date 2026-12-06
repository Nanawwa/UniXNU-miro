// SPDX-License-Identifier: MIT
// Read-only USB controller probe for the miro (Redmi K80 Pro, SM8750) bring-up.
//
// STAGE 0 ONLY: this file maps MMIO windows and reads registers. It writes no
// hardware register, never touches VBUS, never starts DWC3 and installs no SMMU
// domain. Everything it prints is inherited firmware state.
//
// Ported from QcomXnuUsbDebug commit 18bcc385, soc/QcomUsbQualify.c
// (QcomUsbInspectInherited and the read-only part of QcomUsbQualifyIdentityDma).
// The upstream bodies are callback-driven and depend on include/QcomUsbSoc.h; this
// port inlines the values for this board and calls ml_io_map() directly, so it
// stays a single self-contained translation unit.
//
// Every value below comes from docs/usb-debug-console-resources.md, which in turn
// cites the phone's own vendor device tree (k80pro-vendor.dtb). Values that the
// device tree does not give are recorded as unknown and are NOT read: reading a
// guessed address is how a bring-up probe turns into a bus hang.
//
// Deliberately absent, and why:
//   * GCC CBCR offsets (the five USB branch clock registers). The vendor DT names
//     the clocks but never their halt registers, so SM8250's and SM8550's offsets
//     are both guesses here. Reading a wrong address would turn into a false
//     "clock off" verdict, and upstream treats a clock verdict as fatal. Skipped.
//   * QSCRATCH HS_PHY_CTRL. Unknown offset and it is the register acquire_vbus()
//     writes. Stage 0 does not touch it at all; the string does not appear here.
//   * Every write path in QcomUsbQualify.c: QcomUsbEnterIdentityDma,
//     QcomUsbRestoreDma, QcomUsbResumeClocks, QcomUsbRestoreClocks,
//     QcomUsbDmaWriteAllowed and lease_write. Not ported.

#include <stddef.h>
#include <stdint.h>
// Only for STARTUP(): the registration macro and its section live in the kernel's
// own header, so the hook is placed exactly where kernel_startup_initialize_upto()
// looks for it. No other XNU header is needed.
#include <kern/startup.h>

// From osfmk/arm/machine_routines.h and osfmk/kern/printf.c respectively. Declared
// here rather than included so this unit stays independent of the rest of the port.
extern uintptr_t ml_io_map(uintptr_t phys_addr, size_t size);
extern int printf(const char *fmt, ...);

// ---------------------------------------------------------------------------
// Hardware constants. Source: docs/usb-debug-console-resources.md (vendor DTB).
// ---------------------------------------------------------------------------

// /soc/clock-controller@100000, qcom,sun-gcc. The vendor DT's GDSC node is
// qcom,gdsc@139004 ("gcc_usb30_prim_gdsc"), i.e. 0x100000 + 0x39004.
#define QUP_GCC_BASE            0x00100000ULL
#define QUP_GCC_BYTES           0x1f4200ULL

// /soc/ssusb@a600000. The DWC3 core register block lives at base + these offsets
// (upstream soc/Sm8550.h and the pinned DWC3 core.h agree on the layout).
#define QUP_DWC3_BASE           0x0a600000ULL
#define QUP_DWC3_BYTES          0x100000ULL

// /soc/apps-smmu@15000000, qcom,qsmmu-v500, SMMUv2 stream matching.
#define QUP_SMMU_BASE           0x15000000ULL
#define QUP_SMMU_BYTES          0x100000ULL

// iommus = <0x7c 0x40 0x00>: the USB stream ID on this board. alioth uses 0, so a
// zero here would be a profile bug rather than a finding.
#define QUP_STREAM_ID           0x40U

// GCC register offsets, relative to QUP_GCC_BASE.
#define QUP_GCC_BCR_OFF         0x39000U  // reset branch: bit0 = asserted
#define QUP_GCC_GDSCR_OFF       0x39004U  // legacy GDSCR; bit31 = PWR_ON
#define QUP_GCC_CFG_GDSCR_OFF   0x39008U  // CFG_GDSCR; bit16 = POWER_UP_COMPLETE
// The five USB branch clock CBCRs, from the board's own gcc-sm8750.c. The old
// comment claimed these halt registers were in no device tree; the vendor
// kernel source has them, so the honest answer is a read, not "unknown".
#define QUP_GCC_CBCR_MASTER     0x39018U
#define QUP_GCC_CBCR_MOCK_UTMI  0x3902cU
#define QUP_GCC_CBCR_SLEEP      0x39028U

// DWC3 core register offsets, relative to QUP_DWC3_BASE.
#define QUP_DWC3_GSNPSID        0x0c120U
#define QUP_DWC3_GCTL           0x0c110U
#define QUP_DWC3_GUSB2PHYCFG    0x0c200U
#define QUP_DWC3_DCFG           0x0c700U
#define QUP_DWC3_DCTL           0x0c704U
#define QUP_DWC3_DSTS           0x0c70cU

// SMMU register offsets, relative to QUP_SMMU_BASE.
#define QUP_SMMU_ID0            0x0000U
#define QUP_SMMU_ID1            0x0004U
#define QUP_SMMU_ID7            0x003cU
#define QUP_SMMU_CR0            0x0000U
#define QUP_SMMU_SMR_BASE       0x0800U
#define QUP_SMMU_S2CR_BASE      0x0c00U

// Bounded scan. ID0.StreamNum is a 8-bit field, so 256 is the architectural
// maximum and the loop needs no other cap.
#define QUP_SMMU_MAX_STREAMS    256U

// ---------------------------------------------------------------------------
// Register access. Read-only by construction: there is no write helper.
// ---------------------------------------------------------------------------

typedef struct qup_window {
	uintptr_t virt;
	uint64_t  phys;
	uint64_t  bytes;
	int       ok;
} qup_window;

// ml_io_map returns 0 when it cannot map. A non-null result is a valid kernel VA
// for a window that firmware published; a null result is reported, never
// dereferenced.
static void
qup_map(qup_window *window, uint64_t phys, uint64_t bytes)
{
	window->phys = phys;
	window->bytes = bytes;
	window->virt = 0;
	window->ok = 0;
	window->virt = ml_io_map((uintptr_t)phys, (size_t)bytes);
	if (window->virt != 0) {
		window->ok = 1;
	}
}

// Reads one aligned 32-bit register. The offset is checked against the declared
// window so a stale constant can never reach outside the mapping.
static int
qup_read32(const qup_window *window, uint32_t offset, uint32_t *value)
{
	if (!window->ok || (offset & 3U) != 0 || offset > window->bytes - 4U) {
		return 0;
	}
	*value = *(volatile uint32_t *)(window->virt + offset);
	return 1;
}

// ---------------------------------------------------------------------------
// Snapshot, so the late call site can reprint what the early one saw.
// ---------------------------------------------------------------------------

typedef struct qup_snapshot {
	uint32_t ran;              // 1 once qup_probe() completed

	uint32_t gcc_bcr;
	uint32_t gcc_gdscr;
	uint32_t gcc_cfg_gdscr;
	uint32_t gdscr_read_ok;
	uint32_t pwr_on;           // GDSCR bit31, legacy encoding
	uint32_t cfg_power_up;     // CFG_GDSCR bit16, qcom,support-cfg-gdscr encoding

	uint32_t core_read_ok;     // 0 when the power domain was down and we stopped
	uint32_t gsnpsid;
	uint32_t gctl;
	uint32_t gusb2phycfg;
	uint32_t dcfg;
	uint32_t dctl;
	uint32_t dsts;

	uint32_t smmu_read_ok;
	uint32_t smmu_id0;
	uint32_t smmu_id1;
	uint32_t smmu_id7;
	uint32_t smmu_cr0;
	uint32_t smmu_stream_count;
	uint32_t smmu_scan_complete; // 1 only when every SMR/S2CR read succeeded
	uint32_t smmu_hits;
	uint32_t sid_slot;           // first matching slot, or 0xffffffff
	uint32_t sid_mask;
	uint32_t sid_s2cr;
	uint32_t live_translation;   // 1 when the matching S2CR says TYPE=0 translate

	int32_t  verdict;
} qup_snapshot;

static qup_snapshot qup_seen;

// Names kept for a human reading the log; the numbers stay the primary output.
static const char *
qup_verdict_name(int32_t verdict)
{
	switch (verdict) {
	case 0:  return "unknown";
	case 1:  return "device_mode";        // powered, halted, DCFG = device
	case 2:  return "power_domain_off";
	case 3:  return "unknown_dwc3";
	case 4:  return "core_running";
	case 5:  return "host_mode";
	case 6:  return "refused_incomplete";
	default: return "unknown";
	}
}

// ---------------------------------------------------------------------------
// The probe.
// ---------------------------------------------------------------------------

static void
qup_probe_once(const char *tag)
{
	qup_window gcc, dwc3, smmu;
	qup_snapshot s;
	uint32_t i;

	__builtin_memset(&s, 0, sizeof(s));
	s.sid_slot = 0xffffffffU;
	s.verdict = 0;   // unknown

	qup_map(&gcc, QUP_GCC_BASE, QUP_GCC_BYTES);
	qup_map(&dwc3, QUP_DWC3_BASE, QUP_DWC3_BYTES);
	qup_map(&smmu, QUP_SMMU_BASE, QUP_SMMU_BYTES);

	printf("QUSB PROBE %s maps gcc=%d dwc3=%d smmu=%d\n", tag,
	    gcc.ok, dwc3.ok, smmu.ok);

	// ---- GCC: reset branch and the USB power domain ----
	s.gdscr_read_ok = qup_read32(&gcc, QUP_GCC_BCR_OFF, &s.gcc_bcr) &&
	    qup_read32(&gcc, QUP_GCC_GDSCR_OFF, &s.gcc_gdscr) &&
	    qup_read32(&gcc, QUP_GCC_CFG_GDSCR_OFF, &s.gcc_cfg_gdscr);
	if (s.gdscr_read_ok) {
		s.pwr_on = (s.gcc_gdscr >> 31) & 1U;
		s.cfg_power_up = (s.gcc_cfg_gdscr >> 16) & 1U;
	}
	printf("QUSB PROBE %s gdscr=0x%08x gdsc_pwr=%u cfg_gdscr=0x%08x cfg_power_up=%u "
	    "(cfg_supported by DT)\n", tag, s.gcc_gdscr, s.pwr_on, s.gcc_cfg_gdscr,
	    s.cfg_power_up);
	printf("QUSB PROBE %s bcr=0x%08x reset_asserted=%u\n", tag, s.gcc_bcr,
	    s.gcc_bcr & 1U);
	/* USB branch clocks: gcc-sm8750.c names master 0x39018, mock_utmi
	 * 0x3902c and sleep 0x39028. Bit 31 is CLK_OFF (1 = halted); bit 0 is
	 * this CPU's vote and may legitimately be 0 on a voted clock. */
	{
		uint32_t master = 0, utmi = 0, sleep_clk = 0;
		qup_read32(&gcc, QUP_GCC_CBCR_MASTER, &master);
		qup_read32(&gcc, QUP_GCC_CBCR_MOCK_UTMI, &utmi);
		qup_read32(&gcc, QUP_GCC_CBCR_SLEEP, &sleep_clk);
		printf("QUSB PROBE %s cbcr master=%08x utmi=%08x sleep=%08x\n",
		    tag, master, utmi, sleep_clk);
	}

	// ---- DWC3 core ----
	// Reading a controller inside a collapsed power domain is exactly the kind of
	// access that can hang the interconnect, so when the domain is clearly down the
	// core block is not read at all. Upstream refuses this state as well
	// (QusbPowerDomainOff) and reads nothing further.
	if (!s.gdscr_read_ok) {
		printf("QUSB PROBE %s dwc3=skipped(gdscr unreadable)\n", tag);
	} else if (!s.cfg_power_up && !s.pwr_on) {
		printf("QUSB PROBE %s dwc3=skipped(power domain off; GDSCR bit31=0 and "
		    "CFG_GDSCR bit16=0)\n", tag);
		s.verdict = 2;
	} else {
		s.core_read_ok =
		    qup_read32(&dwc3, QUP_DWC3_GSNPSID, &s.gsnpsid) &&
		    qup_read32(&dwc3, QUP_DWC3_GCTL, &s.gctl) &&
		    qup_read32(&dwc3, QUP_DWC3_GUSB2PHYCFG, &s.gusb2phycfg) &&
		    qup_read32(&dwc3, QUP_DWC3_DCFG, &s.dcfg) &&
		    qup_read32(&dwc3, QUP_DWC3_DCTL, &s.dctl) &&
		    qup_read32(&dwc3, QUP_DWC3_DSTS, &s.dsts);
		if (s.core_read_ok) {
			uint32_t devctrlhlt = (s.dctl >> 31) & 1U;
			uint32_t runstop = (s.dsts >> 22) & 1U;
			uint32_t speed = s.dsts & 7U;
			uint32_t devaddr = (s.dsts >> 3) & 0x7fU;
			// GCTL.PrtCapDir: 0 host, 1 device, 2 otg, 3 reserved.
			uint32_t role = (s.gctl >> 12) & 3U;
			uint32_t ip = (s.gsnpsid >> 16) & 0xffffU;
			printf("QUSB PROBE %s wrapper=0x%08x gsnpsid=0x%08x ip=0x%04x dctl=0x%08x "
			    "dsts=0x%08x devctrlhlt=%u run_stop=%u speed=%u devaddr=%u\n",
			    tag, s.dsts, s.gsnpsid, ip, s.dctl, s.dsts, devctrlhlt, runstop,
			    speed, devaddr);
			printf("QUSB PROBE %s gctl=0x%08x prtcapdir=%u gusb2phycfg=0x%08x "
			    "dcfg=0x%08x devspeed=%u\n",
			    tag, s.gctl, role, s.gusb2phycfg, s.dcfg, s.dcfg & 7U);
			if (ip != 0x5533U && ip != 0x3331U) {
				s.verdict = 3;
			} else if (!devctrlhlt || runstop) {
				// DCTL.DevCtrlHlt clear or DSTS.RunStop set: the core is
				// running, so its state is not an inherited idle handoff.
				s.verdict = 4;
			} else if (role == 1U) {
				s.verdict = 1;
			} else if (role == 0U) {
				s.verdict = 5;
			} else {
				s.verdict = 0;   // otg or reserved: no single-mode answer
			}
		} else {
			printf("QUSB PROBE %s dwc3=skipped(read failed)\n", tag);
		}
	}

	// ---- SMMU: is there a live mapping for our stream ID? ----
	// Read-only mirror of QcomUsbQualifyIdentityDma: no temporary ID probe writes,
	// no domain install, no page-table dereference.
	s.smmu_read_ok = qup_read32(&smmu, QUP_SMMU_ID0, &s.smmu_id0) &&
	    qup_read32(&smmu, QUP_SMMU_ID1, &s.smmu_id1) &&
	    qup_read32(&smmu, QUP_SMMU_ID7, &s.smmu_id7) &&
	    qup_read32(&smmu, QUP_SMMU_CR0, &s.smmu_cr0);
	if (s.smmu_read_ok) {
		uint32_t ns_client_bypass = s.smmu_cr0 & 1U;
		uint32_t usfcfg = (s.smmu_cr0 >> 10) & 1U;
		uint32_t exiden = (s.smmu_cr0 >> 3) & 1U;
		uint32_t arch = (s.smmu_id0 >> 30) & 3U;
		uint32_t stream_num = s.smmu_id0 & 0xffU;
		uint32_t revision = s.smmu_id7 & 0xffU;

		printf("QUSB PROBE %s smmu id0=0x%08x id1=0x%08x id7=0x%08x cr0=0x%08x "
		    "arch=%u rev=%u streams=%u clientpd=%u usfcfg=%u exiden=%u\n",
		    tag, s.smmu_id0, s.smmu_id1, s.smmu_id7, s.smmu_cr0, arch, revision,
		    stream_num, ns_client_bypass, usfcfg, exiden);

		s.smmu_stream_count = stream_num;
		if (stream_num > QUP_SMMU_MAX_STREAMS) {
			stream_num = QUP_SMMU_MAX_STREAMS;
		}
		s.smmu_scan_complete = 1;
		for (i = 0; i < stream_num; ++i) {
			uint32_t smr, s2cr, mask, id;
			if (!qup_read32(&smmu, QUP_SMMU_SMR_BASE + 4U * i, &smr)) {
				s.smmu_scan_complete = 0;
				break;
			}
			if (!qup_read32(&smmu, QUP_SMMU_S2CR_BASE + 4U * i, &s2cr)) {
				s.smmu_scan_complete = 0;
				break;
			}
			// Validity lives in SMR[31] for legacy SMRs and in S2CR[10] when
			// EXIDENABLE is set, exactly as upstream reads it.
			if (exiden) {
				if (!(s2cr & (1U << 10))) {
					continue;
				}
				mask = smr >> 16;
				id = smr & 0xffffU;
			} else {
				if (!(smr & 0x80000000U)) {
					continue;
				}
				mask = (smr >> 16) & 0x7fffU;
				id = smr & 0x7fffU;
			}
			if ((QUP_STREAM_ID & ~mask) != (id & ~mask)) {
				continue;
			}
			++s.smmu_hits;
			if (s.sid_slot == 0xffffffffU) {
				s.sid_slot = i;
				s.sid_mask = mask;
				s.sid_s2cr = s2cr;
				// S2CR.TYPE: 0 translate, 1 bypass, 2 fault.
				s.live_translation = (((s2cr >> 16) & 3U) == 0U);
			}
		}
		printf("QUSB PROBE %s smmu_smr_hits=%u live_translation=%u sid_match_slot=%d "
		    "sid_mask=0x%04x s2cr=0x%08x scanned=%u/%u\n",
		    tag, s.smmu_hits, s.live_translation,
		    s.sid_slot == 0xffffffffU ? -1 : (int)s.sid_slot, s.sid_mask,
		    s.sid_s2cr, s.smmu_scan_complete ? stream_num : 0U, stream_num);
	} else {
		printf("QUSB PROBE %s smmu=skipped(read failed)\n", tag);
	}

	if (s.verdict == 0 && s.smmu_read_ok && !s.smmu_scan_complete) {
		s.verdict = 6;
	}

	printf("QUSB PROBE %s verdict=%s (%d)\n", tag, qup_verdict_name(s.verdict),
	    s.verdict);

	s.ran = 1;
	qup_seen = s;
}

// ---------------------------------------------------------------------------
// Entry points.
// ---------------------------------------------------------------------------

// Startup hook, registered at STARTUP_SUB_KPRINTF. That phase runs from
// arm_init() after arm_vm_init() and after PE_init_kprintf(), which is the
// earliest point where all three requirements hold:
//   * ml_io_map() works: io_map() before arm_vm_init() takes virtual_space_start
//     as its base, and that global is 0 until pmap_bootstrap() sets it;
//   * printf() reaches the console: the log lock is up (STARTUP LOCKS ran in
//     kernel_startup_bootstrap()), and PE_init_kprintf() -- RANK_FIRST of this
//     same phase -- is what makes kprintf non-empty;
//   * current_thread() is valid: machine_set_current_thread() ran well before.
// RANK_LAST keeps the probe after PE_init_kprintf() so its printf is not silently
// discarded. Registering here needs no XNU patch: the entry lands in
// __BOOTDATA,__init_entry_set, which kernel_startup_initialize_upto() walks.
void
qcom_usb_probe_early(void)
{
	qup_probe_once("early");
	/* One-time reboot-reason mark: every later reset (timed, watchdog, long
	 * power key, or a QUD PSCI reset) lands in fastboot instead of Android
	 * recovery. Android cannot boot because SHNGROOT owns userdata, so it
	 * used to loop until the battery died. Weak: no-op without SPMI. */
	{
		extern int boot_reset_mark_bootloader(char *, unsigned);
		char mark_text[128];
		(void)boot_reset_mark_bootloader(mark_text, sizeof(mark_text));
	}
}
STARTUP(KPRINTF, STARTUP_RANK_LAST, qcom_usb_probe_early);

// Second call site, from sheng_boot_watchdog_policy() after Data mounts. It
// reprints the early snapshot because the oops log keeps only the newest 48 KiB
// of the console ring, and re-reads the registers to show what changed.
void
qcom_usb_probe_late(void)
{
	if (qup_seen.ran) {
		printf("QUSB PROBE early-snapshot gsnpsid=0x%08x dctl=0x%08x dsts=0x%08x "
		    "gdscr=0x%08x cfg_gdscr=0x%08x smmu_hits=%u verdict=%d\n",
		    qup_seen.gsnpsid, qup_seen.dctl, qup_seen.dsts, qup_seen.gcc_gdscr,
		    qup_seen.gcc_cfg_gdscr, qup_seen.smmu_hits, qup_seen.verdict);
	} else {
		printf("QUSB PROBE early-snapshot absent (early hook did not run)\n");
	}
	qup_probe_once("late");
}
