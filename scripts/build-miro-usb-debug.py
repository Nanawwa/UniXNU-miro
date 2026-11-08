#!/usr/bin/env python3
"""Build the QcomXnuUsbDebug USB debug console archive against this kernel's own compile record.

The five freestanding units live in the qcomusb-ref module checkout; the flags are
replayed from the kernel's startup.o.json compile record so the archive uses exactly
the ABI, includes and diagnostics settings the kernel was built with. The board's
SM8750 hardware profile (soc/Sm8750.h inside the module) is selected with
-DQUD_SOC_HEADER, and XNU_QCOM_USB_DEBUG must match the C macro the XNU patches
compile the console wiring with (configs/miro_defconfig maps it from
CONFIG_XNU_QCOM_USB_DEBUG=y).
"""
import json
from pathlib import Path
import subprocess
import sys

# The reference module checkout: this board keeps it next to UniXNU-miro, the same
# place scripts/build.py was run against the kernel's compile record by hand.
REF = Path('/root/k80pro-port/qcomusb-ref')

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / 'build/miro-usb-debug'
OUT.mkdir(parents=True, exist_ok=True)

RECORD = ROOT / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/osfmk/DEVELOPMENT/startup.o.json'

UNITS = ('kernel/QcomXnuUsbDebug.c', 'kernel/QcomUsbScreenshot.c',
         'usb/Dwc3.c', 'soc/QcomUsbQualify.c',
         'soc/QcomUsbDmaDomain.c')

sys.path.insert(0, str(REF / 'scripts'))
from build import compile_flags  # noqa: E402

record = json.loads(RECORD.read_text().strip().rstrip(','))
flags, cwd = compile_flags(record)

# The kernel's own record carries no -DXNU_QCOM_USB_DEBUG (the kernel units get it
# from CFLAGS_EXTRA); this archive defines it here so every unit agrees on it, and
# -DXNU_BOOT_PROGRESS is dropped so the record's value never selects a sink this
# module only weak-imports anyway.
drop_prefixes = ('-DXNU_BOOT_PROGRESS=', '-Wl,-U,')
flags = [f for f in flags if not f.startswith(drop_prefixes)]
defines = ['-I' + str(REF),
           '-I' + str(REF / 'kernel'),
           '-I' + str(REF / 'include'),
           '-DQUD_SOC_HEADER="soc/Sm8750.h"',
           '-DXNU_QCOM_USB_DEBUG=1',
           '-Wno-reserved-identifier',
           '-Wno-pre-c11-compat',
           '-Wno-switch-default']

objects = []
for unit in UNITS:
    obj = OUT / (Path(unit).stem + '.o')
    command = flags + defines + ['-c', str(REF / unit), '-o', str(obj)]
    with (OUT / (Path(unit).stem + '.log')).open('wb') as log:
        result = subprocess.run(command, cwd=cwd, stdout=log, stderr=subprocess.STDOUT)
    if result.returncode:
        raise SystemExit((OUT / (Path(unit).stem + '.log')).read_text(errors='replace')[-4000:])
    objects.append(str(obj))

# The kernel wiring under XNU_QCOM_USB_DEBUG weak-imports two optional sinks the
# board does not define yet (boot_progress_persist: boot progress is off;
# boot_reset_bootloader: the board's IMEM reset path is a later stage). This
# board's cctools-port static linker refuses undefined weak imports, so the
# archive carries weak fallback definitions (package/QcomUsbDebugStubs.c): a
# later stage defines either name strongly and wins over these.
stub_source = Path('/root/k80pro-port/UniXNU-miro/package/QcomUsbDebugStubs.c')
stub_obj = OUT / 'QcomUsbDebugStubs.o'
stub_command = flags + ['-c', str(stub_source), '-o', str(stub_obj)]
with (OUT / 'QcomUsbDebugStubs.log').open('wb') as log:
    result = subprocess.run(stub_command, cwd=cwd, stdout=log, stderr=subprocess.STDOUT)
if result.returncode:
    raise SystemExit((OUT / 'QcomUsbDebugStubs.log').read_text(errors='replace')[-4000:])
objects.append(str(stub_obj))

archive = OUT / 'libQcomXnuUsbDebug.a'

archive.unlink(missing_ok=True)
subprocess.run(['xcrun', 'ar', 'rcs', str(archive), *objects], check=True)

# The console wiring in pe_kprintf.c/serial_console.c calls exactly this list; any
# missing export means the XNU patch and this archive disagree.
import hashlib
import shutil
nm = shutil.which('llvm-nm') or 'xcrun'
nm_cmd = [nm] if nm == shutil.which('llvm-nm') else ['xcrun', 'nm']
defined = subprocess.run([*nm_cmd, '--defined-only', '--extern-only', str(archive)],
                         capture_output=True, text=True, check=True).stdout
exports = {line.split()[-1] for line in defined.splitlines()
           if line.strip() and not line.endswith(':')}
required = {'_qcom_usb_debug_' + name for name in
            ('init', 'write', 'putc', 'enqueue', 'poll', 'panic_prepare', 'panic_drain',
             'stop', 'get_status', 'control_start', 'control_take_reboot',
             'control_arm_reboot', 'control_reboot_failed', 'wait_drained',
             'register_screenshot', 'register_framebuffer')}
missing = required - exports
if missing:
    raise SystemExit('libQcomXnuUsbDebug.a is missing public exports: ' + str(sorted(missing)))

(OUT / 'build-report.json').write_text(json.dumps({
    'compile_record_sha256': hashlib.sha256(RECORD.read_bytes()).hexdigest(),
    'archive_sha256': hashlib.sha256(archive.read_bytes()).hexdigest(),
    'units': list(UNITS),
}, indent=2) + '\n')
print('PASS: miro USB debug console archive built')
