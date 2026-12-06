// SPDX-License-Identifier: MIT
// Reboot-into-fastboot control for miro (SM8750), transplanted from the sheng
// board's BootReset.c / BootResetCore.h. One byte of the PMIC SDAM reboot-reason
// cell is written through the SPMI arbiter, then PSCI SYSTEM_RESET. Marking it
// once early makes EVERY later reset -- timed, watchdog, or a long power-key
// press -- land in fastboot instead of Android, which is what stops the reboot
// loop that drained the battery.
//
// Addresses verified against this phone's own dtb-live.dtb:
//   spmi-pmic-arb cnfg 0xc42d000 / core 0xc400000 / chnls 0xc500000 /
//   obsrvr 0xc440000, and sdam@7100 (BR_SDAM_PPID 0x071). Same layout as
//   sheng (SM8550), so the arbiter-v7 register code is used unchanged.
#include <stdint.h>
typedef unsigned long vm_offset_t;
typedef unsigned long vm_size_t;
extern vm_offset_t ml_io_map_unmappable(vm_offset_t, vm_size_t, uint32_t);
extern int ml_io_unmap(vm_offset_t, vm_size_t);
extern int printf(const char *, ...);
extern void bzero(void *, unsigned long);

enum {
  SpmiCore = 0xc400000, SpmiCoreSize = 0x3000,
  SpmiObsrvr = 0xc440000, SpmiChnls = 0xc500000,
  SpmiCnfg = 0xc42d000, SpmiCnfgSize = 0x4000,
  PsciSystemReset = 0x84000009u
};

enum {
  BR_VERSION_V7_MIN = 0x70000000u, BR_VERSION_V8_MIN = 0x80000000u,
  BR_FEATURES = 0x04, BR_FEATURES_APIDS_MASK = 0x7ffu,
  BR_APID_MAP = 0x2000, BR_CNFG_OWNER = 0x00,
  BR_OBS_EE_STRIDE = 0x8000, BR_OBS_APID_STRIDE = 0x20,
  BR_CHNL_APID_STRIDE = 0x1000,
  BR_CMD = 0x00, BR_STATUS = 0x08, BR_WDATA0 = 0x10, BR_RDATA0 = 0x18,
  BR_OP_EXT_WRITEL = 0, BR_OP_EXT_READL = 1,
  BR_STATUS_DONE = 1u << 0, BR_STATUS_ERRORS = 0xeu,
  BR_SDAM_PPID = 0x071, BR_REBOOT_CELL = 0x48,
  BR_REBOOT_MASK = 0xfe, BR_REBOOT_SHIFT = 1, BR_REBOOT_BOOTLOADER = 2,
  BR_POLLS = 100000
};

struct br_arbiter {
  volatile uint32_t *core;
  volatile uint32_t *cnfg;
  uint8_t ee;
};
struct br_found { uint32_t version, apids; int apid, owner; };

static uint32_t br_cmd(uint8_t op, uint8_t byte_addr, uint8_t bc)
{
  return ((uint32_t)op << 27) | ((uint32_t)byte_addr << 4) | (bc & 7u);
}

static int br_find(const struct br_arbiter *a, struct br_found *f)
{
  f->version = a->core[0];
  f->apids = a->core[BR_FEATURES / 4] & BR_FEATURES_APIDS_MASK;
  f->apid = -1; f->owner = -1;
  if (f->version < BR_VERSION_V7_MIN || f->version >= BR_VERSION_V8_MIN) return 1;
  if (!f->apids || f->apids > 1024) return 2;
  for (uint32_t i = 0; i < f->apids; ++i) {
    uint32_t map = a->core[(BR_APID_MAP + 4 * i) / 4];
    if (!map || ((map >> 8) & 0xfff) != BR_SDAM_PPID) continue;
    int owner = (int)(a->cnfg[(BR_CNFG_OWNER + 4 * i) / 4] & 7u);
    if (f->apid < 0 || owner == a->ee) { f->apid = (int)i; f->owner = owner; }
  }
  return f->apid < 0 ? 3 : 0;
}

static int br_wait(volatile uint32_t *base)
{
  for (unsigned n = 0; n < BR_POLLS; ++n) {
    uint32_t s = base[BR_STATUS / 4];
    if (s & BR_STATUS_DONE) return (s & BR_STATUS_ERRORS) ? 2 : 0;
  }
  return 1;
}

static int br_read8(volatile uint32_t *obs, const struct br_arbiter *a,
                    int apid, uint8_t byte_addr, uint8_t *value)
{
  volatile uint32_t *ch = obs + (BR_OBS_EE_STRIDE * a->ee +
      BR_OBS_APID_STRIDE * (uint32_t)apid) / 4;
  ch[BR_CMD / 4] = br_cmd(BR_OP_EXT_READL, byte_addr, 0);
  int rc = br_wait(ch);
  if (rc) return rc;
  *value = (uint8_t)ch[BR_RDATA0 / 4];
  return 0;
}

static int br_write8(volatile uint32_t *chn, int apid, uint8_t byte_addr, uint8_t value)
{
  volatile uint32_t *ch = chn + (BR_CHNL_APID_STRIDE * (uint32_t)apid) / 4;
  ch[BR_WDATA0 / 4] = value;
  ch[BR_CMD / 4] = br_cmd(BR_OP_EXT_WRITEL, byte_addr, 0);
  return br_wait(ch);
}

static int br_set_bootloader(volatile uint32_t *obs, volatile uint32_t *chn,
    const struct br_arbiter *a, int apid, uint8_t *before, uint8_t *after)
{
  int rc = br_read8(obs, a, apid, BR_REBOOT_CELL, before);
  if (rc) return 10 + rc;
  uint8_t next = (uint8_t)((*before & ~BR_REBOOT_MASK) |
      (BR_REBOOT_BOOTLOADER << BR_REBOOT_SHIFT));
  rc = br_write8(chn, apid, BR_REBOOT_CELL, next);
  if (rc) return 20 + rc;
  rc = br_read8(obs, a, apid, BR_REBOOT_CELL, after);
  if (rc) return 30 + rc;
  return *after == next ? 0 : 40;
}

static volatile uint32_t *br_map(uint64_t phys, uint64_t size)
{
  return (volatile uint32_t *)ml_io_map_unmappable((vm_offset_t)phys, (vm_size_t)size, 7);
}

struct reset_maps {
  struct br_arbiter a;
  struct br_found f;
  volatile uint32_t *obs, *chn;
  uint64_t obs_size, chn_size;
  int find;
};

static void br_clear(struct reset_maps *m)
{
  bzero(m, sizeof(*m));
}

static void br_unmap_all(struct reset_maps *m)
{
  if (m->a.core) ml_io_unmap((vm_offset_t)m->a.core, SpmiCoreSize);
  if (m->a.cnfg) ml_io_unmap((vm_offset_t)m->a.cnfg, SpmiCnfgSize);
  if (m->obs) ml_io_unmap((vm_offset_t)m->obs, (vm_size_t)m->obs_size);
  if (m->chn) ml_io_unmap((vm_offset_t)m->chn, (vm_size_t)m->chn_size);
  br_clear(m);
}

static int br_open_maps(struct reset_maps *m, int want_write)
{
  br_clear(m);
  m->find = -1;
  m->a.ee = 0;
  m->a.core = br_map(SpmiCore, SpmiCoreSize);
  m->a.cnfg = br_map(SpmiCnfg, SpmiCnfgSize);
  if (!m->a.core || !m->a.cnfg) return 1;
  m->find = br_find(&m->a, &m->f);
  if (m->find) return 2;
  m->obs_size = ((uint64_t)BR_OBS_APID_STRIDE * ((uint64_t)m->f.apid + 1) + 0xfff) & ~0xfffull;
  m->obs = br_map(SpmiObsrvr, m->obs_size);
  if (!m->obs) return 3;
  if (want_write) {
    m->chn_size = (uint64_t)BR_CHNL_APID_STRIDE * ((uint64_t)m->f.apid + 1);
    m->chn = br_map(SpmiChnls, m->chn_size);
    if (!m->chn) return 4;
  }
  return 0;
}

static void br_psci_reset(void)
{
  register uint64_t x0 __asm__("x0") = PsciSystemReset;
  register uint64_t x1 __asm__("x1") = 0, x2 __asm__("x2") = 0, x3 __asm__("x3") = 0;
  __asm__ volatile("smc #0" : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3) ::
      "memory", "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11", "x12", "x13",
      "x14", "x15", "x16", "x17");
}

// Mark once, early: every later reset lands in fastboot. Stops the Android loop.
int boot_reset_mark_bootloader(char *text, unsigned cap)
{
  struct reset_maps m;
  uint8_t before = 0xff, after = 0xff;
  int rc = br_open_maps(&m, 1);
  if (rc) { printf("mark refused: open=%d find=%d", rc, m.find); (void)text; (void)cap; br_unmap_all(&m); return rc; }
  if (m.f.owner != m.a.ee) { printf("mark refused: apid %d owned by EE %d", m.f.apid, m.f.owner); (void)text; (void)cap; br_unmap_all(&m); return 5; }
  rc = br_set_bootloader(m.obs, m.chn, &m.a, m.f.apid, &before, &after);
  printf("mark: cell %02x -> %02x rc=%d", before, after, rc); (void)text; (void)cap;
  br_unmap_all(&m);
  return rc ? 10 + rc : 0;
}

// Strong definition replacing QcomUsbDebugStubs.c's weak one: write the cell
// and reset, so a QUD reboot request also lands in fastboot.
int boot_reset_bootloader(char *text, unsigned cap)
{
  struct reset_maps m;
  uint8_t before = 0xff, after = 0xff;
  int rc = br_open_maps(&m, 1);
  if (rc) { printf("reset refused: open=%d find=%d", rc, m.find); (void)text; (void)cap; br_unmap_all(&m); return rc; }
  if (m.f.owner != m.a.ee) { printf("reset refused: apid %d owned by EE %d", m.f.apid, m.f.owner); (void)text; (void)cap; br_unmap_all(&m); return 5; }
  rc = br_set_bootloader(m.obs, m.chn, &m.a, m.f.apid, &before, &after);
  printf("reset: cell %02x -> %02x rc=%d", before, after, rc); (void)text; (void)cap;
  br_unmap_all(&m);
  if (rc) return 10 + rc;
  br_psci_reset();
  return 99;
}
