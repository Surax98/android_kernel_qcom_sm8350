// SPDX-License-Identifier: GPL-2.0-only
/*
 * LG bootloader (LK) log reader.
 *
 * LG's LK leaves its log in RAM right after the ramoops zones. The msm-4.9
 * driver (drivers/soc/qcom/lge/lge_bootloader_log.c, LG sdm845 kernel source)
 * printed all of it into dmesg; this one copies it once at probe and serves
 * it as /proc/lk_log (root only), so the kernel log is not flooded.
 */

#include <linux/io.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/proc_fs.h>
#include <linux/slab.h>
#include <linux/string.h>

#define LOGBUF_SIG	0x6c6f6762	/* "bgol" */

struct log_buffer {
	u32 sig;
	u32 size;
	u32 end;
	u32 start;	/* log text starts here */
};

static char *lk_log;
static size_t lk_log_len;

static ssize_t lk_log_read(struct file *file, char __user *buf, size_t count,
			   loff_t *ppos)
{
	return simple_read_from_buffer(buf, count, ppos, lk_log, lk_log_len);
}

static const struct file_operations lk_log_fops = {
	.read = lk_log_read,
	.llseek = default_llseek,
};

static int bootlog_probe(struct platform_device *pdev)
{
	struct resource *res = platform_get_resource(pdev, IORESOURCE_MEM, 0);
	struct log_buffer hdr;
	size_t max;
	void *va;

	if (!res || resource_size(res) <= sizeof(hdr))
		return -EINVAL;

	/* no-map carveout, not System RAM: memremap gives a cacheable mapping */
	va = memremap(res->start, resource_size(res), MEMREMAP_WB);
	if (!va)
		return -ENOMEM;

	memcpy(&hdr, va, sizeof(hdr));
	if (hdr.sig != LOGBUF_SIG) {
		dev_info(&pdev->dev, "no bootloader log (sig %#x)\n", hdr.sig);
		memunmap(va);
		return -ENODEV;
	}

	max = resource_size(res) - offsetof(struct log_buffer, start);
	lk_log = kvmalloc(max, GFP_KERNEL);
	if (!lk_log) {
		memunmap(va);
		return -ENOMEM;
	}
	memcpy(lk_log, va + offsetof(struct log_buffer, start), max);
	memunmap(va);
	lk_log_len = strnlen(lk_log, max);

	if (!proc_create("lk_log", 0400, NULL, &lk_log_fops)) {
		kvfree(lk_log);
		return -ENOMEM;
	}

	dev_info(&pdev->dev, "bootloader log: %zu bytes in /proc/lk_log\n",
		 lk_log_len);
	return 0;
}

static const struct of_device_id bootlog_of_match[] = {
	{ .compatible = "bootlog" },
	{}
};

static struct platform_driver bootlog_driver = {
	.probe = bootlog_probe,
	.driver = {
		.name = "lge-bootlog",
		.of_match_table = bootlog_of_match,
		.suppress_bind_attrs = true,
	},
};
builtin_platform_driver(bootlog_driver);
