// SPDX-License-Identifier: GPL-2.0-only
/*
 * Legacy (pre-4.12, "v1") ION ABI for prebuilt userspace.
 *
 * Based on "ion: Add compatibility with legacy Ion v1 ABI" by Danny Lin and
 * dianlujitao (msm-4.19). Ported to the msm-5.4 ION driver, with these
 * differences:
 *  - a legacy handle is a dma-buf fd; MAP/SHARE/IMPORT return a new fd for
 *    the same buffer and FREE closes the handle, so the v1 reference
 *    semantics (handle and fds are independent references) are kept;
 *  - the msm cache maintenance ioctls ('M' 0-2) map to dma-buf CPU access;
 *  - 32-bit callers are handled by their own command numbers (the structs
 *    containing size_t / pointers have different sizes), so the generic
 *    compat_ptr_ioctl path works.
 * libion probes the ABI with FREE(handle 0), which keeps returning -ENOTTY,
 * so libion based clients keep using the v2 ABI.
 */

#include <linux/dma-buf.h>
#include <linux/file.h>
#include <linux/fs.h>
#include <linux/syscalls.h>
#include <linux/uaccess.h>
#include <uapi/linux/ion.h>
#include <uapi/linux/msm_ion.h>

#include "ion_private.h"

typedef int ion_user_handle_t;

struct ion_old_allocation_data {
	size_t len;
	size_t align;
	unsigned int heap_id_mask;
	unsigned int flags;
	ion_user_handle_t handle;
};

struct ion_old_allocation_data32 {
	u32 len;
	u32 align;
	u32 heap_id_mask;
	u32 flags;
	ion_user_handle_t handle;
};

struct ion_fd_data {
	ion_user_handle_t handle;
	int fd;
};

struct ion_handle_data {
	ion_user_handle_t handle;
};

struct ion_flush_data {
	ion_user_handle_t handle;
	int fd;
	void __user *vaddr;
	unsigned int offset;
	unsigned int length;
};

struct ion_flush_data32 {
	ion_user_handle_t handle;
	int fd;
	u32 vaddr;
	unsigned int offset;
	unsigned int length;
};

#define ION_OLD_IOC_ALLOC	_IOWR(ION_IOC_MAGIC, 0, struct ion_old_allocation_data)
#define ION_OLD_IOC_ALLOC32	_IOWR(ION_IOC_MAGIC, 0, struct ion_old_allocation_data32)
#define ION_OLD_IOC_FREE	_IOWR(ION_IOC_MAGIC, 1, struct ion_handle_data)
#define ION_OLD_IOC_MAP		_IOWR(ION_IOC_MAGIC, 2, struct ion_fd_data)
#define ION_OLD_IOC_SHARE	_IOWR(ION_IOC_MAGIC, 4, struct ion_fd_data)
#define ION_OLD_IOC_IMPORT	_IOWR(ION_IOC_MAGIC, 5, struct ion_fd_data)
#define ION_OLD_IOC_SYNC	_IOWR(ION_IOC_MAGIC, 7, struct ion_fd_data)

struct ion_custom_data {
	unsigned int cmd;
	unsigned long arg;
};

struct ion_custom_data32 {
	u32 cmd;
	u32 arg;
};

#define ION_OLD_IOC_CUSTOM	_IOWR(ION_IOC_MAGIC, 6, struct ion_custom_data)
#define ION_OLD_IOC_CUSTOM32	_IOWR(ION_IOC_MAGIC, 6, struct ion_custom_data32)

#define ION_OLD_IOC_CLEAN_CACHES	_IOWR('M', 0, struct ion_flush_data)
#define ION_OLD_IOC_INV_CACHES		_IOWR('M', 1, struct ion_flush_data)
#define ION_OLD_IOC_CLEAN_INV_CACHES	_IOWR('M', 2, struct ion_flush_data)
#define ION_OLD_IOC_CLEAN_CACHES32	_IOWR('M', 0, struct ion_flush_data32)
#define ION_OLD_IOC_INV_CACHES32	_IOWR('M', 1, struct ion_flush_data32)
#define ION_OLD_IOC_CLEAN_INV_CACHES32	_IOWR('M', 2, struct ion_flush_data32)

/* Return a new fd for the dma-buf behind @fd, or a negative error. */
static int ion_legacy_dup_dmabuf_fd(int fd)
{
	struct dma_buf *dmabuf;
	int newfd;

	dmabuf = dma_buf_get(fd);
	if (IS_ERR(dmabuf))
		return PTR_ERR(dmabuf);

	newfd = dma_buf_fd(dmabuf, O_CLOEXEC);
	if (newfd < 0)
		dma_buf_put(dmabuf);
	return newfd;
}

static int ion_legacy_free(int handle)
{
	struct dma_buf *dmabuf;

	/* libion's ABI probe: report that v1 FREE does not exist. */
	if (!handle)
		return -ENOTTY;

	/* Only ever close fds that are dma-bufs. */
	dmabuf = dma_buf_get(handle);
	if (IS_ERR(dmabuf))
		return -EINVAL;
	dma_buf_put(dmabuf);

	return ksys_close(handle);
}

static int ion_legacy_cache_op(unsigned int nr, int handle, int fd,
			       unsigned int offset, unsigned int length)
{
	struct dma_buf *dmabuf;
	int ret = 0;

	dmabuf = dma_buf_get(handle ? handle : fd);
	if (IS_ERR(dmabuf))
		return PTR_ERR(dmabuf);

	if (!length) {
		offset = 0;
		length = dmabuf->size;
	}
	if (offset > dmabuf->size || length > dmabuf->size - offset) {
		ret = -EINVAL;
		goto out;
	}

	switch (nr) {
	case 0: /* clean: write back CPU caches */
		ret = dma_buf_end_cpu_access_partial(dmabuf, DMA_TO_DEVICE,
						     offset, length);
		break;
	case 1: /* invalidate: discard stale CPU cache lines */
		ret = dma_buf_begin_cpu_access_partial(dmabuf, DMA_FROM_DEVICE,
						       offset, length);
		break;
	default: /* clean + invalidate */
		ret = dma_buf_begin_cpu_access_partial(dmabuf, DMA_BIDIRECTIONAL,
						       offset, length);
		if (!ret)
			ret = dma_buf_end_cpu_access_partial(dmabuf,
							     DMA_BIDIRECTIONAL,
							     offset, length);
		break;
	}
out:
	dma_buf_put(dmabuf);
	return ret;
}

/* msm cache maintenance ('M' 0-2), called directly or through CUSTOM. */
static long ion_legacy_msm_ioctl(unsigned int cmd, void __user *uarg)
{
	switch (cmd) {
	case ION_OLD_IOC_CLEAN_CACHES:
	case ION_OLD_IOC_INV_CACHES:
	case ION_OLD_IOC_CLEAN_INV_CACHES: {
		struct ion_flush_data d;

		if (copy_from_user(&d, uarg, sizeof(d)))
			return -EFAULT;
		return ion_legacy_cache_op(_IOC_NR(cmd), d.handle, d.fd,
					   d.offset, d.length);
	}
	case ION_OLD_IOC_CLEAN_CACHES32:
	case ION_OLD_IOC_INV_CACHES32:
	case ION_OLD_IOC_CLEAN_INV_CACHES32: {
		struct ion_flush_data32 d;

		if (copy_from_user(&d, uarg, sizeof(d)))
			return -EFAULT;
		return ion_legacy_cache_op(_IOC_NR(cmd), d.handle, d.fd,
					   d.offset, d.length);
	}
	default:
		return -ENOIOCTLCMD;
	}
}

/* Returns -ENOIOCTLCMD for commands that are not part of the legacy ABI. */
long ion_legacy_ioctl(unsigned int cmd, unsigned long arg)
{
	void __user *uarg = (void __user *)arg;
	long ret;

	ret = ion_legacy_msm_ioctl(cmd, uarg);
	if (ret != -ENOIOCTLCMD)
		return ret;

	switch (cmd) {
	case ION_OLD_IOC_ALLOC: {
		struct ion_old_allocation_data d;
		int fd;

		if (copy_from_user(&d, uarg, sizeof(d)))
			return -EFAULT;
		fd = ion_alloc_fd(d.len, d.heap_id_mask, d.flags);
		if (fd < 0)
			return fd;
		d.handle = fd;
		if (copy_to_user(uarg, &d, sizeof(d))) {
			ksys_close(fd);
			return -EFAULT;
		}
		return 0;
	}
	case ION_OLD_IOC_ALLOC32: {
		struct ion_old_allocation_data32 d;
		int fd;

		if (copy_from_user(&d, uarg, sizeof(d)))
			return -EFAULT;
		fd = ion_alloc_fd(d.len, d.heap_id_mask, d.flags);
		if (fd < 0)
			return fd;
		d.handle = fd;
		if (copy_to_user(uarg, &d, sizeof(d))) {
			ksys_close(fd);
			return -EFAULT;
		}
		return 0;
	}
	case ION_OLD_IOC_FREE: {
		struct ion_handle_data d;

		if (copy_from_user(&d, uarg, sizeof(d)))
			return -EFAULT;
		return ion_legacy_free(d.handle);
	}
	case ION_OLD_IOC_MAP:
	case ION_OLD_IOC_SHARE:
	case ION_OLD_IOC_IMPORT: {
		struct ion_fd_data d;
		int fd;

		if (copy_from_user(&d, uarg, sizeof(d)))
			return -EFAULT;
		fd = ion_legacy_dup_dmabuf_fd(cmd == ION_OLD_IOC_IMPORT ?
					      d.fd : d.handle);
		if (fd < 0)
			return fd;
		if (cmd == ION_OLD_IOC_IMPORT)
			d.handle = fd;
		else
			d.fd = fd;
		if (copy_to_user(uarg, &d, sizeof(d))) {
			ksys_close(fd);
			return -EFAULT;
		}
		return 0;
	}
	case ION_OLD_IOC_SYNC: {
		struct ion_fd_data d;

		if (copy_from_user(&d, uarg, sizeof(d)))
			return -EFAULT;
		return ion_legacy_cache_op(2, 0, d.fd, 0, 0);
	}
	case ION_OLD_IOC_CUSTOM: {
		struct ion_custom_data d;

		if (copy_from_user(&d, uarg, sizeof(d)))
			return -EFAULT;
		ret = ion_legacy_msm_ioctl(d.cmd, (void __user *)d.arg);
		return ret == -ENOIOCTLCMD ? -ENOTTY : ret;
	}
	case ION_OLD_IOC_CUSTOM32: {
		struct ion_custom_data32 d;

		if (copy_from_user(&d, uarg, sizeof(d)))
			return -EFAULT;
		ret = ion_legacy_msm_ioctl(d.cmd, (void __user *)(unsigned long)d.arg);
		return ret == -ENOIOCTLCMD ? -ENOTTY : ret;
	}
	default:
		return -ENOIOCTLCMD;
	}
}
