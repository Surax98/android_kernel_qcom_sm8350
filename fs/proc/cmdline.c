// SPDX-License-Identifier: GPL-2.0
#include <linux/fs.h>
#include <linux/init.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/string.h>
#include <asm/setup.h>

static char proc_command_line[COMMAND_LINE_SIZE];

static int cmdline_proc_show(struct seq_file *m, void *v)
{
	seq_puts(m, proc_command_line);
	seq_putc(m, '\n');
	return 0;
}

/*
 * Bootloaders of system-as-root devices pass skip_initramfs for normal boot.
 * With INITRAMFS_IGNORE_SKIP_FLAG the ramdisk is used anyway, so hide the flag
 * and tell two-stage init that this is a normal (not recovery) boot.
 */
static void __init proc_command_line_init(void)
{
	char *p;

	strscpy(proc_command_line, saved_command_line, sizeof(proc_command_line));
	p = strstr(proc_command_line, "skip_initramfs");
	if (!p)
		return;
	if (IS_ENABLED(CONFIG_INITRAMFS_IGNORE_SKIP_FLAG))
		memcpy(p, "want_initramfs", 14);
	if (IS_ENABLED(CONFIG_PROC_CMDLINE_APPEND_ANDROID_FORCE_NORMAL_BOOT))
		strlcat(proc_command_line, " androidboot.force_normal_boot=1",
			sizeof(proc_command_line));
}

static int __init proc_cmdline_init(void)
{
	proc_command_line_init();
	proc_create_single("cmdline", 0, NULL, cmdline_proc_show);
	return 0;
}
fs_initcall(proc_cmdline_init);
