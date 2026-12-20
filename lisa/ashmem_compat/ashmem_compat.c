// SPDX-License-Identifier: GPL-2.0-only
/*
 * Minimal shmem-backed /dev/ashmem compatibility driver for Android 14
 * userspace (FMQ, SensorService, AshmemAllocator, GenerationRegistry) on
 * Linux 6.18 kernels built without CONFIG_RUST / CONFIG_ASHMEM.
 */

#include <linux/fs.h>
#include <linux/miscdevice.h>
#include <linux/mm.h>
#include <linux/mman.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/shmem_fs.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/uaccess.h>
#include <linux/uio.h>

#define ASHMEM_NAME_LEN		256
#define ASHMEM_NAME_DEF		"dev/ashmem"
#define ASHMEM_NAME_PREFIX	"dev/ashmem/"
#define ASHMEM_NAME_PREFIX_LEN	(sizeof(ASHMEM_NAME_PREFIX) - 1)
#define ASHMEM_FULL_NAME_LEN	(ASHMEM_NAME_LEN + ASHMEM_NAME_PREFIX_LEN)

#define ASHMEM_NOT_PURGED	0
#define ASHMEM_IS_PINNED	1

struct ashmem_pin {
	__u32 offset;
	__u32 len;
};

#define __ASHMEMIOC		0x77
#define ASHMEM_SET_NAME		_IOW(__ASHMEMIOC, 1, char[ASHMEM_NAME_LEN])
#define ASHMEM_GET_NAME		_IOR(__ASHMEMIOC, 2, char[ASHMEM_NAME_LEN])
#define ASHMEM_SET_SIZE		_IOW(__ASHMEMIOC, 3, size_t)
#define ASHMEM_GET_SIZE		_IO(__ASHMEMIOC, 4)
#define ASHMEM_SET_PROT_MASK	_IOW(__ASHMEMIOC, 5, unsigned long)
#define ASHMEM_GET_PROT_MASK	_IO(__ASHMEMIOC, 6)
#define ASHMEM_PIN		_IOW(__ASHMEMIOC, 7, struct ashmem_pin)
#define ASHMEM_UNPIN		_IOW(__ASHMEMIOC, 8, struct ashmem_pin)
#define ASHMEM_GET_PIN_STATUS	_IO(__ASHMEMIOC, 9)
#define ASHMEM_PURGE_ALL_CACHES	_IO(__ASHMEMIOC, 10)
#define ASHMEM_GET_FILE_ID	_IOR(__ASHMEMIOC, 11, unsigned long)

#ifdef CONFIG_COMPAT
#include <linux/compat.h>
#define COMPAT_ASHMEM_SET_SIZE		_IOW(__ASHMEMIOC, 3, compat_size_t)
#define COMPAT_ASHMEM_SET_PROT_MASK	_IOW(__ASHMEMIOC, 5, compat_ulong_t)
#define COMPAT_ASHMEM_GET_FILE_ID	_IOR(__ASHMEMIOC, 11, compat_ulong_t)
#endif

#define PROT_MASK		(PROT_EXEC | PROT_READ | PROT_WRITE)

struct ashmem_area {
	char name[ASHMEM_FULL_NAME_LEN];
	struct file *file;
	size_t size;
	unsigned long prot_mask;
	struct mutex lock;
};

static int ashmem_open(struct inode *inode, struct file *file)
{
	struct ashmem_area *asma;

	asma = kzalloc(sizeof(*asma), GFP_KERNEL);
	if (!asma)
		return -ENOMEM;

	strscpy(asma->name, ASHMEM_NAME_PREFIX, sizeof(asma->name));
	asma->prot_mask = PROT_MASK;
	mutex_init(&asma->lock);
	file->private_data = asma;

	return nonseekable_open(inode, file);
}

static int ashmem_release(struct inode *inode, struct file *file)
{
	struct ashmem_area *asma = file->private_data;

	if (asma->file)
		fput(asma->file);
	mutex_destroy(&asma->lock);
	kfree(asma);

	return 0;
}

static inline vm_flags_t calc_vm_may_flags(unsigned long prot)
{
	return _calc_vm_trans(prot, PROT_READ, VM_MAYREAD) |
	       _calc_vm_trans(prot, PROT_WRITE, VM_MAYWRITE) |
	       _calc_vm_trans(prot, PROT_EXEC, VM_MAYEXEC);
}

static inline vm_flags_t calc_vm_prot_bits_mask(unsigned long prot)
{
	return _calc_vm_trans(prot, PROT_READ, VM_READ) |
	       _calc_vm_trans(prot, PROT_WRITE, VM_WRITE) |
	       _calc_vm_trans(prot, PROT_EXEC, VM_EXEC);
}

static int ashmem_mmap(struct file *file, struct vm_area_struct *vma)
{
	struct ashmem_area *asma = file->private_data;
	int ret = 0;

	mutex_lock(&asma->lock);

	if (!asma->size) {
		ret = -EINVAL;
		goto out;
	}

	if ((vma->vm_flags & ~calc_vm_prot_bits_mask(asma->prot_mask)) &
	    (VM_READ | VM_WRITE | VM_EXEC)) {
		ret = -EPERM;
		goto out;
	}

	vm_flags_clear(vma, calc_vm_may_flags(~asma->prot_mask));

	if (!asma->file) {
		const char *name = asma->name[ASHMEM_NAME_PREFIX_LEN] ?
				   asma->name : ASHMEM_NAME_DEF;
		struct file *vmfile = shmem_file_setup(name, asma->size, vma->vm_flags);

		if (IS_ERR(vmfile)) {
			ret = PTR_ERR(vmfile);
			goto out;
		}
		vmfile->f_mode |= FMODE_LSEEK;
		asma->file = vmfile;
	}

	get_file(asma->file);
	vma_set_file(vma, asma->file);
	ret = asma->file->f_op->mmap(asma->file, vma);
	if (ret)
		fput(asma->file);

out:
	mutex_unlock(&asma->lock);
	return ret;
}

static ssize_t ashmem_read_iter(struct kiocb *iocb, struct iov_iter *iter)
{
	struct ashmem_area *asma = iocb->ki_filp->private_data;
	ssize_t ret;

	mutex_lock(&asma->lock);
	if (!asma->file) {
		ret = 0;
	} else {
		struct file *vmfile = asma->file;
		get_file(vmfile);
		mutex_unlock(&asma->lock);
		ret = vfs_iter_read(vmfile, iter, &iocb->ki_pos, 0);
		fput(vmfile);
		return ret;
	}
	mutex_unlock(&asma->lock);
	return ret;
}

static int set_name(struct ashmem_area *asma, void __user *name)
{
	char local[ASHMEM_NAME_LEN];
	int ret = 0;

	if (copy_from_user(local, name, sizeof(local)))
		return -EFAULT;
	local[ASHMEM_NAME_LEN - 1] = '\0';

	mutex_lock(&asma->lock);
	if (asma->file)
		ret = -EINVAL;
	else
		strscpy(asma->name + ASHMEM_NAME_PREFIX_LEN, local, ASHMEM_NAME_LEN);
	mutex_unlock(&asma->lock);
	return ret;
}

static int get_name(struct ashmem_area *asma, void __user *name)
{
	char local[ASHMEM_NAME_LEN];

	mutex_lock(&asma->lock);
	strscpy(local, asma->name[ASHMEM_NAME_PREFIX_LEN] ?
		asma->name + ASHMEM_NAME_PREFIX_LEN : ASHMEM_NAME_DEF, sizeof(local));
	mutex_unlock(&asma->lock);

	return copy_to_user(name, local, sizeof(local)) ? -EFAULT : 0;
}

static int set_prot_mask(struct ashmem_area *asma, unsigned long prot)
{
	int ret = 0;

	mutex_lock(&asma->lock);
	if ((asma->prot_mask & prot) != prot)
		ret = -EINVAL;
	else
		asma->prot_mask = prot;
	mutex_unlock(&asma->lock);
	return ret;
}

static long ashmem_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct ashmem_area *asma = file->private_data;
	long ret = -ENOTTY;

	switch (cmd) {
	case ASHMEM_SET_NAME:
		ret = set_name(asma, (void __user *)arg);
		break;
	case ASHMEM_GET_NAME:
		ret = get_name(asma, (void __user *)arg);
		break;
	case ASHMEM_SET_SIZE:
		mutex_lock(&asma->lock);
		if (asma->file)
			ret = -EINVAL;
		else {
			asma->size = (size_t)arg;
			ret = 0;
		}
		mutex_unlock(&asma->lock);
		break;
	case ASHMEM_GET_SIZE:
		ret = asma->size;
		break;
	case ASHMEM_SET_PROT_MASK:
		ret = set_prot_mask(asma, arg);
		break;
	case ASHMEM_GET_PROT_MASK:
		ret = asma->prot_mask;
		break;
	case ASHMEM_PIN:
		ret = ASHMEM_NOT_PURGED;
		break;
	case ASHMEM_UNPIN:
	case ASHMEM_PURGE_ALL_CACHES:
		ret = 0;
		break;
	case ASHMEM_GET_PIN_STATUS:
		ret = ASHMEM_IS_PINNED;
		break;
	case ASHMEM_GET_FILE_ID:
		if (copy_to_user((void __user *)arg, &asma, sizeof(unsigned long)))
			ret = -EFAULT;
		else
			ret = 0;
		break;
	}
	return ret;
}

#ifdef CONFIG_COMPAT
static long compat_ashmem_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	switch (cmd) {
	case COMPAT_ASHMEM_SET_SIZE:
		cmd = ASHMEM_SET_SIZE;
		break;
	case COMPAT_ASHMEM_SET_PROT_MASK:
		cmd = ASHMEM_SET_PROT_MASK;
		break;
	case COMPAT_ASHMEM_GET_FILE_ID: {
		struct ashmem_area *asma = file->private_data;
		compat_ulong_t id = (compat_ulong_t)(unsigned long)asma;

		return copy_to_user(compat_ptr(arg), &id, sizeof(id)) ? -EFAULT : 0;
	}
	}
	return ashmem_ioctl(file, cmd, arg);
}
#endif

static const struct file_operations ashmem_fops = {
	.owner = THIS_MODULE,
	.open = ashmem_open,
	.release = ashmem_release,
	.mmap = ashmem_mmap,
	.read_iter = ashmem_read_iter,
	.unlocked_ioctl = ashmem_ioctl,
#ifdef CONFIG_COMPAT
	.compat_ioctl = compat_ashmem_ioctl,
#endif
};

static struct miscdevice ashmem_misc = {
	.minor = MISC_DYNAMIC_MINOR,
	.name = "ashmem",
	.fops = &ashmem_fops,
	.mode = 0666,
};

static int __init ashmem_compat_init(void)
{
	int ret = misc_register(&ashmem_misc);

	if (ret)
		pr_err("ashmem_compat: misc_register failed: %d\n", ret);
	else
		pr_info("ashmem_compat: registered /dev/ashmem (shmem-backed)\n");
	return ret;
}

static void __exit ashmem_compat_exit(void)
{
	misc_deregister(&ashmem_misc);
}

module_init(ashmem_compat_init);
module_exit(ashmem_compat_exit);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Minimal shmem-backed /dev/ashmem compatibility driver");
