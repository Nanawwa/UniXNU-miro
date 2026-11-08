// SPDX-License-Identifier: MIT
// Weak fallbacks for the two optional sinks the QcomXnuUsbDebug archive
// weak-imports. The board does not define either yet:
//   boot_progress_persist  boot progress is off (CONFIG_XNU_BOOT_PROGRESS=n),
//                          so the sink's one diagnostic line is simply lost.
//   boot_reset_bootloader  writes the IMEM reboot-reason cell and resets; the
//                          board's own IMEM mapping for it is a later stage, so
//                          the stub refuses (non-zero return) and the module
//                          reports "QCOM USB REBOOT refused" while staying up,
//                          which is exactly the documented fallback behaviour.
// A later stage that provides the real paths defines these strongly and wins.
#include <stdint.h>

__attribute__((weak)) void boot_progress_persist(const char *line, uint32_t color)
{
	(void)line;
	(void)color;
}

__attribute__((weak)) int boot_reset_bootloader(char *text, unsigned size)
{
	(void)size;
	if (text && size > 0) {
		const char *refusal = "no board IMEM reset path yet";
		unsigned i = 0;
		while (refusal[i] && i + 1 < size) {
			text[i] = refusal[i];
			i++;
		}
		text[i] = '\0';
	}
	return -1;
}
