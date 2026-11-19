// SPDX-License-Identifier: GPL-2.0
/*
 * fpc1541_tee - transport for the nio's FPC (FPC1541) fingerprint sensor.
 *
 * The sensor sits on a TrustZone-reserved SPI bus and is driven only by FPC's
 * fpctzfingerprint Trusted Application. This driver is the normal-world half:
 * it powers and resets the sensor, relays its interrupt, loads the
 * vendor-signed TA (and its cmnlib) via the QSEECOM SCM calls added in
 * 0029-firmware-qcom-scm-qseecom-app-load, and shuttles opaque command buffers
 * between a userspace service and the TA. It interprets none of those bytes --
 * enrol/identify/template logic lives in the userspace fingerprint service and
 * in the TA. See docs/fingerprint.md.
 *
 * TA images come from /lib/firmware (fpctzfingerprint.{mdt,bNN}, cmnlib*,
 * extracted from the phone's own modem partition; proprietary, not shipped).
 */
#include <linux/arm-smccc.h>
#include <linux/atomic.h>
#include <linux/cleanup.h>
#include <linux/delay.h>
#include <linux/dma-mapping.h>
#include <linux/elf.h>
#include <linux/firmware.h>
#include <linux/firmware/qcom/qcom_scm.h>
#include <linux/firmware/qcom/qcom_tzmem.h>
#include <linux/gpio.h>
#include <linux/gpio/consumer.h>
#include <linux/gpio/driver.h>
#include <linux/interrupt.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/regulator/consumer.h>
#include <linux/slab.h>
#include <linux/soc/qcom/mdt_loader.h>
#include <linux/uaccess.h>
#include <linux/wait.h>

#include "fpc1541_tee.h"

#define FPC_TA_NAME		"fpctzfingerprint"
#define FPC_CMNLIB		"cmnlib"
#define FPC_MSG_MAX		(64 * 1024)	/* generous cap on one TA exchange */
#define FPC_TAC_MAX		(4 * 1024 * 1024)	/* images / template db blobs */
#define FPC_RESET_SETTLE_US	1250

/* cmnlib is usually already resident; (re)loading it resets TZ on this device */
static bool load_cmnlib;
module_param(load_cmnlib, bool, 0644);
MODULE_PARM_DESC(load_cmnlib, "load cmnlib before the TA (off: assume it is already resident)");

/*
 * The QSEE "secure app region" -- the carve-out TZ loads apps into. On stock it is
 * announced to TZ by the UEFI QSEECOM driver (stock DT: qcom,appsbl-qseecom-support,
 * secapp-region 0x82400000+0x3a00000). With u-boot booting Linux straight from hyp,
 * UEFI never runs, so TZ has no app region and APP_START fails with -EINVAL.
 * Announce it ourselves (once per boot) before the first app load.
 */
static bool app_region = true;
module_param(app_region, bool, 0644);
MODULE_PARM_DESC(app_region, "send TZ the QSEE app region notification before loading the TA");
static ulong app_region_base = 0x82400000;
module_param(app_region_base, ulong, 0644);
static ulong app_region_size = 0x3a00000;
module_param(app_region_size, ulong, 0644);

static ulong region_x7 = 3;
module_param(region_x7, ulong, 0644);
static ulong region_arginfo = 0x22;
module_param(region_arginfo, ulong, 0644);
static ulong region_size_arg = 24;
module_param(region_size_arg, ulong, 0644);
/* notify argument form: 0 = firmware-correct (arg0 = region base, arg1 = region
 * size; no struct) -- the default, matches the stock UEFI provider. Legacy
 * struct-pointer forms (arg0 = &buf, arg1 = region_size_arg), kept for A/B only:
 * 1 = packed 32-bit {u32 cmd;u32 addr;u32 size}, 2 = packed 64-bit {u32 cmd;u64
 * addr;u64 size}, other = natural 64-bit {u32 cmd;pad;u64 addr;u64 size} */
static ulong region_layout;
module_param(region_layout, ulong, 0644);
static bool region_fast;	/* use a fast (atomic) SMC instead of std/yielding */
module_param(region_fast, bool, 0644);
/* iterate the notify encoding without ever doing APP_START (which wedges the
 * SHM bridge on failure and forces a reboot): LOAD then returns the notify a0 */
static bool notify_only;
module_param(notify_only, bool, 0644);
static int fpc_last_notify;

/* QHEE normally hands the secapp region's ownership to TZ; u-boot@EL2 does not, so
 * TZ can announce (notify) the region but not ALLOCATE an app in it (APP_START ->
 * QSEE -283, dest=0 in the TZ diag). Transfer the region to the TZ VMID ourselves
 * via hyp_assign (qcom_scm_assign_mem) so TZ can place apps there. */
static bool assign_region;
module_param(assign_region, bool, 0644);
static ulong region_vmid = 1;	/* QCOM_SCM_VMID_TZ */
module_param(region_vmid, ulong, 0644);

#define FPC_QSEE_OWNER_QSEE_OS		50
#define FPC_QSEE_SVC_APP_MGR		1
#define FPC_QSEE_APP_REGION_NOTIFY	5
#define FPC_SCM_INTERRUPTED		1

/*
 * Yielding QSEE calls can be preempted by a normal-world interrupt: TZ returns
 * a0 = INTERRUPTED, a1 = the resume function id, and a session token in x6.
 * The resume call must hand x6 back (ARM_SMCCC_QUIRK_QCOM_A6, as mainline
 * qcom_scm does). Resuming with x6 = 0 makes TZ fail the call (-1, TZ diag
 * event 70020a <resume id>), which looked like a random load failure.
 */
static void fpc_smc(unsigned long a0, unsigned long a1, unsigned long a2,
		    unsigned long a3, unsigned long a4, unsigned long a5,
		    unsigned long a7, struct arm_smccc_res *res)
{
	struct arm_smccc_quirk quirk = { .id = ARM_SMCCC_QUIRK_QCOM_A6 };

	quirk.state.a6 = 0;
	do {
		arm_smccc_smc_quirk(a0, a1, a2, a3, a4, a5, quirk.state.a6, a7,
				    res, &quirk);
		if (res->a0 == FPC_SCM_INTERRUPTED)
			a0 = res->a1;
	} while (res->a0 == FPC_SCM_INTERRUPTED);
}
#define FPC_SCM_VMID_HLOS		3

/* QSEE_OS/APP_MGR/NOTIFY_REGION_ID (cmd 5). RE of the stock UEFI QSEECOM provider
 * (TzDxe/ScmDxe in xbl_a, see motorola_nio/docs/fingerprint.md "Session 5") shows the
 * real call is NOT a pointer to a qsee_notify_app struct. The dispatcher (ScmDxe
 * FUN_2ff8 case 0xc) issues:
 *   x0 = 0x32000105 | SMC64,  arginfo = QCOM_SCM_ARGS(2, RW, VAL) = 0x22,
 *   arg0 (x2) = region_base (the physical address ITSELF, RW-typed),
 *   arg1 (x3) = region_size (VAL),  x7 = HLOS.
 * The "cmd_id = 13" that the downstream kernel puts in a struct is only the UEFI
 * selector, consumed by the provider, never sent to TZ. Session 3 passed arg0 = a
 * pointer to {cmd_id,addr,size} + arg1 = struct size and got a constant -2 (TZ saw a
 * heap address where it wanted 0x82400000). This is the firmware-correct form.
 * The relocatable secure-app region is normally announced by appsbl
 * (stock DT: qcom,appsbl-qseecom-support); the u-boot-as-hyp chain skips it, so
 * without this APP_START has no region to place the app in and fails. x7 = HLOS as
 * patch 0030. region_layout >= 1 keeps the old struct-pointer forms for A/B only. */
#define FPC_QSEE_APP_NOTIFY_CMD_ID	13
static int fpc_app_region_notify(struct device *dev)
{
	static bool done;
	struct arm_smccc_res res;
	unsigned long a0;
	dma_addr_t pa = 0;
	u64 bridge = 0;
	void *buf = NULL;
	unsigned long arg0 = 0, arg1 = 0;
	int ret;

	if (done || !app_region)
		return 0;

	a0 = ARM_SMCCC_CALL_VAL(region_fast ? ARM_SMCCC_FAST_CALL : ARM_SMCCC_STD_CALL,
				ARM_SMCCC_SMC_64, FPC_QSEE_OWNER_QSEE_OS,
				(FPC_QSEE_SVC_APP_MGR << 8) | FPC_QSEE_APP_REGION_NOTIFY);

	if (region_layout == 0) {
		/* Firmware-correct: base and size as the two direct args, no struct. */
		arg0 = app_region_base;
		arg1 = app_region_size;
	} else {
		/* Legacy (session 3) struct-pointer forms, kept for comparison only. */
		buf = dma_alloc_coherent(dev, PAGE_SIZE, &pa, GFP_KERNEL);
		if (!buf)
			return -ENOMEM;
		memset(buf, 0, 64);
		*(u32 *)(buf + 0) = FPC_QSEE_APP_NOTIFY_CMD_ID;
		switch (region_layout) {
		case 1:	/* packed 32-bit: cmd@0, addr@4, size@8 */
			*(u32 *)(buf + 4) = app_region_base;
			*(u32 *)(buf + 8) = app_region_size;
			break;
		case 2:	/* packed 64-bit: cmd@0, addr@4, size@12 */
			*(u64 *)(buf + 4)  = app_region_base;
			*(u64 *)(buf + 12) = app_region_size;
			break;
		default: /* natural 64-bit: cmd@0, addr@8, size@16 */
			*(u64 *)(buf + 8)  = app_region_base;
			*(u64 *)(buf + 16) = app_region_size;
			break;
		}

		ret = qcom_tzmem_shm_bridge_create(pa, PAGE_SIZE, &bridge);
		if (ret == -EOPNOTSUPP)
			bridge = 0;
		else if (ret) {
			dma_free_coherent(dev, PAGE_SIZE, buf, pa);
			return ret;
		}
		arg0 = pa;
		arg1 = region_size_arg;
	}

	/* arginfo 0x22 = QCOM_SCM_ARGS(2, RW, VAL): arg0 = region base (RW),
	 * arg1 = region size (VAL). */
	fpc_smc(a0, region_arginfo, arg0, arg1, 0, 0, region_x7, &res);

	dev_info(dev, "QSEE region %#lx+%#lx notify (layout %lu arginfo %#lx x7 %lu): a0 %ld a1 %#lx a2 %#lx a3 %#lx\n",
		 app_region_base, app_region_size, region_layout, region_arginfo, region_x7,
		 (long)res.a0, res.a1, res.a2, res.a3);

	if (bridge)
		qcom_tzmem_shm_bridge_delete(bridge);
	if (buf)
		dma_free_coherent(dev, PAGE_SIZE, buf, pa);

	/* a0 == 0 means TZ accepted (a1 may flag "already set"); don't block the
	 * app load on a non-zero here -- let APP_START be the judge. */
	fpc_last_notify = (int)(long)res.a0;
	if ((long)res.a0 == 0)
		done = true;
	return 0;
}

/* Transfer the secapp region to the TZ VMID (what QHEE used to do). */
static int fpc_assign_region(struct device *dev)
{
	u64 src = BIT(FPC_SCM_VMID_HLOS);
	struct qcom_scm_vmperm dest = { .vmid = region_vmid, .perm = QCOM_SCM_PERM_RWX };
	int ret = qcom_scm_assign_mem(app_region_base, app_region_size, &src, &dest, 1);

	dev_info(dev, "assign region %#lx+%#lx HLOS->vmid %lu: %d\n",
		 app_region_base, app_region_size, region_vmid, ret);
	return ret;
}

/* Bring-up: issue APP_START as a raw SMC to see TZ's own status codes (the SCM
 * core folds -2/-3 into -EINVAL), with knobs for the client VMID and SHM bridge. */
static bool raw_start = true;
module_param(raw_start, bool, 0644);
static ulong start_x7 = FPC_SCM_VMID_HLOS;
module_param(start_x7, ulong, 0644);
static bool start_bridge = true;
module_param(start_bridge, bool, 0644);
/* pass img_len as the segment bytes only (TZ adds mdt_len itself) */
static bool img_excl_mdt;
/* bring-up: load another firmware TA through the same path as a control */
static char *ta_name = FPC_TA_NAME;
module_param(ta_name, charp, 0444);
module_param(img_excl_mdt, bool, 0644);
/* Replicate the rest of UEFI LoadSecureApps: load the 64-bit services (whole signed
 * ELFs, from <name>.mbn) via LOAD_SERVICES before the TA, like cmnlib. */
static bool load_cmnlib64;
module_param(load_cmnlib64, bool, 0644);
static bool load_keymaster;
module_param(load_keymaster, bool, 0644);
/* skip the SHM-bridge delete after a load: a failed load's delete returns EBUSY and
 * the retry storm wraps the TZ diag ring before it can be read. One-shot diagnostic. */
static bool no_bridge_delete;
module_param(no_bridge_delete, bool, 0644);

static int fpc_raw_app_start(struct device *dev, u32 cmd, const void *img,
			     size_t mdt_len, size_t img_len, u32 *app_id)
{
	/* TZ range-checks [pa, pa + mdt_len + img_len) (TZ diag log event 0x400054),
	 * so the buffer and its SHM bridge must cover that much, not just img_len */
	size_t alloc_len = PAGE_ALIGN(mdt_len + img_len);
	struct arm_smccc_res res;
	dma_addr_t pa;
	u64 bridge = 0;
	unsigned long a0;
	void *buf;
	int ret = 0;

	buf = dma_alloc_coherent(dev, alloc_len, &pa, GFP_KERNEL);
	if (!buf)
		return -ENOMEM;
	memcpy(buf, img, img_len);
	memset(buf + img_len, 0, alloc_len - img_len);
	if (start_bridge) {
		ret = qcom_tzmem_shm_bridge_create(pa, alloc_len, &bridge);
		dev_info(dev, "image %pad+%#zx bridge %d handle %#llx\n", &pa, alloc_len, ret, bridge);
		if (ret)
			goto out;
	}

	a0 = ARM_SMCCC_CALL_VAL(ARM_SMCCC_STD_CALL, ARM_SMCCC_SMC_64,
				FPC_QSEE_OWNER_QSEE_OS, (FPC_QSEE_SVC_APP_MGR << 8) | cmd);
	fpc_smc(a0, 0x3 /* 3 VALs */, mdt_len,
		img_excl_mdt ? img_len - mdt_len : img_len, pa, 0, start_x7, &res);
	dev_info(dev, "raw APP_MGR cmd %u x7 %lu: a0 %ld a1 %#lx a2 %#lx a3 %#lx\n",
		 cmd, start_x7, (long)res.a0, res.a1, res.a2, res.a3);

	if ((long)res.a0)
		ret = -EIO;
	else if (res.a1 != 0 /* QSEOS_RESULT_SUCCESS */)
		ret = -EREMOTEIO;
	else
		*app_id = res.a3;

	if (bridge && !no_bridge_delete)
		qcom_tzmem_shm_bridge_delete(bridge);
out:
	dma_free_coherent(dev, alloc_len, buf, pa);
	return ret;
}

struct fpc_tee {
	struct device *dev;
	struct miscdevice misc;
	struct regulator *vcc;
	struct gpio_desc *reset;	/* active-low in DT */
	bool reset_raw;			/* fallback line: raw level, low = in reset */
	int irq;
	struct gpio_desc *irq_gpio;	/* fallback line: level is readable */

	struct mutex lock;		/* serialises TA access and state */
	struct qcom_tzmem_pool *pool;
	u32 app_id;			/* 0 = not loaded */
	bool powered;

	wait_queue_head_t irq_wait;
	atomic_t irq_pending;

	void *qsee_log;			/* QSEE app log ring (tz_log "qsee_log") */
};

/* Assemble "<name>.mdt" + "<name>.bNN" segments into one buffer (TZ parses the
 * ELF and authenticates). Mirrors the downstream qseecom loader. */
static int fpc_load_image(struct fpc_tee *f, const char *name,
			  void **out, size_t *mdt_len, size_t *img_len)
{
	const struct firmware *fw;
	char fn[48];
	size_t total, off;
	unsigned int i, segs;
	unsigned char ei_class;
	void *buf;
	int ret;

	scnprintf(fn, sizeof(fn), "%s.mdt", name);
	ret = request_firmware(&fw, fn, f->dev);
	if (ret)
		return ret;
	if (fw->size < EI_NIDENT + sizeof(struct elf64_hdr)) {
		release_firmware(fw);
		return -EINVAL;
	}

	ei_class = fw->data[EI_CLASS];
	if (ei_class == ELFCLASS64)
		segs = ((const struct elf64_hdr *)fw->data)->e_phnum;
	else if (ei_class == ELFCLASS32)
		segs = ((const struct elf32_hdr *)fw->data)->e_phnum;
	else {
		release_firmware(fw);
		return -EINVAL;
	}

	/* first pass: total size */
	total = fw->size;
	*mdt_len = fw->size;
	release_firmware(fw);
	for (i = 0; i < segs; i++) {
		scnprintf(fn, sizeof(fn), "%s.b%02u", name, i);
		ret = request_firmware(&fw, fn, f->dev);
		if (ret)
			return ret;
		total += fw->size;
		release_firmware(fw);
	}

	buf = kvmalloc(total, GFP_KERNEL);
	if (!buf)
		return -ENOMEM;

	/* second pass: copy mdt then segments in order */
	scnprintf(fn, sizeof(fn), "%s.mdt", name);
	ret = request_firmware(&fw, fn, f->dev);
	if (ret)
		goto err;
	memcpy(buf, fw->data, fw->size);
	off = fw->size;
	release_firmware(fw);
	for (i = 0; i < segs; i++) {
		scnprintf(fn, sizeof(fn), "%s.b%02u", name, i);
		ret = request_firmware(&fw, fn, f->dev);
		if (ret)
			goto err;
		if (off + fw->size > total) {
			release_firmware(fw);
			ret = -EINVAL;
			goto err;
		}
		memcpy(buf + off, fw->data, fw->size);
		off += fw->size;
		release_firmware(fw);
	}

	*out = buf;
	*img_len = total;
	return 0;
err:
	kvfree(buf);
	return ret;
}

/* The hash program segment carries the metadata TZ authenticates (segment type 2
 * in the top nibble of p_flags). mdt_len must cover ELF header + phdrs + that
 * segment; img_len is the end of the furthest segment's file data. */
#define FPC_PT_HASH 2
#define FPC_PT_TYPE(flags) (((flags) >> 24) & 7)

static int fpc_elf_spans(const void *data, size_t size, size_t *mdt_len, size_t *img_len)
{
	size_t mdt = 0, end = 0;
	unsigned int i, phnum, phoff, phentsize;
	unsigned char cls;

	if (size < EI_NIDENT + sizeof(struct elf32_hdr))
		return -EINVAL;
	cls = ((const unsigned char *)data)[EI_CLASS];
	if (cls == ELFCLASS64) {
		const struct elf64_hdr *e = data;

		phoff = e->e_phoff;
		phentsize = e->e_phentsize;
		phnum = e->e_phnum;
	} else if (cls == ELFCLASS32) {
		const struct elf32_hdr *e = data;

		phoff = e->e_phoff;
		phentsize = e->e_phentsize;
		phnum = e->e_phnum;
	} else {
		return -EINVAL;
	}
	if (!phnum || phoff + (size_t)phnum * phentsize > size)
		return -EINVAL;

	for (i = 0; i < phnum; i++) {
		const void *p = data + phoff + (size_t)i * phentsize;
		u32 flags;
		u64 off, filesz;

		if (cls == ELFCLASS64) {
			const struct elf64_phdr *ph = p;

			flags = ph->p_flags; off = ph->p_offset; filesz = ph->p_filesz;
		} else {
			const struct elf32_phdr *ph = p;

			flags = ph->p_flags; off = ph->p_offset; filesz = ph->p_filesz;
		}
		if (off > size || filesz > size - off)
			return -EINVAL;
		if (FPC_PT_TYPE(flags) == FPC_PT_HASH)
			mdt = off + filesz;
		end = max_t(size_t, end, off + filesz);
	}
	if (!mdt)
		return -EINVAL;
	*mdt_len = mdt;
	*img_len = end;
	return 0;
}

/* A whole signed image in "<name>.mbn" (not split): the ELF itself, laid out so
 * TZ reads each segment at its file offset. */
static int fpc_load_whole(struct fpc_tee *f, const char *name,
			  void **out, size_t *mdt_len, size_t *img_len)
{
	const struct firmware *fw;
	char fn[48];
	size_t mdt, end;
	void *buf;
	int ret;

	scnprintf(fn, sizeof(fn), "%s.mbn", name);
	ret = request_firmware(&fw, fn, f->dev);
	if (ret)
		return ret;
	ret = fpc_elf_spans(fw->data, fw->size, &mdt, &end);
	if (ret) {
		release_firmware(fw);
		return ret;
	}
	buf = kvmalloc(end, GFP_KERNEL);
	if (!buf) {
		release_firmware(fw);
		return -ENOMEM;
	}
	memcpy(buf, fw->data, end);
	release_firmware(fw);
	*out = buf;
	*mdt_len = mdt;
	*img_len = end;
	return 0;
}

static int fpc_load_cmnlib(struct fpc_tee *f, const char *name)
{
	size_t mdt_len, img_len;
	void *img;
	int ret;

	/* cmnlib ships as one whole signed ELF (a <name>.mbn, e.g. copied from the
	 * cmnlib partition), not split into .mdt + .bNN like the TA. */
	ret = fpc_load_whole(f, name, &img, &mdt_len, &img_len);
	if (ret)
		return ret == -ENOENT ? 0 : ret;	/* absent: already resident, or 64-bit-only */
	ret = qcom_scm_qseecom_load_cmnlib(img, mdt_len, img_len);
	kvfree(img);
	return ret;
}

static int fpc_ta_load(struct fpc_tee *f)
{
	size_t mdt_len, img_len;
	void *img;
	u32 app_id;
	int ret;

	if (f->app_id)
		return f->app_id;

	/* if it was already loaded (e.g. by a previous run) just adopt it */
	if (qcom_scm_qseecom_app_get_id(ta_name, &app_id) == 0 && app_id) {
		f->app_id = app_id;
		return app_id;
	}

	/* cmnlib is normally already resident (loaded by the bootloader); trying to
	 * (re)load it via LOAD_SERVICES_IMAGE faults TZ into a reset on this device,
	 * so it is off by default. Enable only if a TA actually needs it loaded. */
	if (assign_region)
		fpc_assign_region(f->dev);	/* non-fatal: log and continue */

	ret = fpc_app_region_notify(f->dev);
	if (ret)
		return ret;
	if (notify_only)	/* iterate the notify encoding without touching APP_START */
		return fpc_last_notify ? fpc_last_notify : 0x5EED;

	/* the TA is 32-bit, so only the 32-bit cmnlib (downstream does the same) */
	if (load_cmnlib && raw_start) {
		u32 unused;

		ret = fpc_load_image(f, FPC_CMNLIB, &img, &mdt_len, &img_len);
		if (ret)
			return ret;
		ret = fpc_raw_app_start(f->dev, 7 /* LOAD_SERVICES */, img, mdt_len,
					img_len, &unused);
		kvfree(img);
		dev_info(f->dev, "cmnlib load: %d\n", ret);
		if (ret)
			return ret;
	} else if (load_cmnlib) {
		ret = fpc_load_cmnlib(f, FPC_CMNLIB);
		dev_info(f->dev, "cmnlib load: %d\n", ret);
		if (ret)
			return ret;
	}

	/* the rest of the UEFI secure-world bring-up: the 64-bit services, as whole
	 * signed ELFs (dd'd from the cmnlib64/keymaster partitions to <name>.mbn),
	 * loaded via LOAD_SERVICES like cmnlib. Non-fatal: log and continue. */
	if (load_cmnlib64 || load_keymaster) {
		static const char *const svcs[] = { "cmnlib64", "keymaster" };
		bool want[] = { load_cmnlib64, load_keymaster };
		void *simg;
		size_t smdt, slen;
		u32 unused;
		int i;

		for (i = 0; i < ARRAY_SIZE(svcs); i++) {
			if (!want[i])
				continue;
			ret = fpc_load_whole(f, svcs[i], &simg, &smdt, &slen);
			if (ret) {
				dev_info(f->dev, "%s load_whole: %d\n", svcs[i], ret);
				continue;
			}
			ret = fpc_raw_app_start(f->dev, 7 /* LOAD_SERVICES */, simg, smdt, slen, &unused);
			kvfree(simg);
			dev_info(f->dev, "%s load: %d\n", svcs[i], ret);
		}
	}

	ret = fpc_load_image(f, ta_name, &img, &mdt_len, &img_len);
	if (ret)
		return ret;
	if (raw_start)
		ret = fpc_raw_app_start(f->dev, 1 /* APP_START */, img, mdt_len, img_len, &app_id);
	else
		ret = qcom_scm_qseecom_app_load(img, mdt_len, img_len, &app_id);
	kvfree(img);
	dev_info(f->dev, "APP_START mdt %zu img %zu: %d\n", mdt_len, img_len, ret);
	if (ret)
		return ret;

	f->app_id = app_id;
	dev_info(f->dev, "fpctzfingerprint loaded, app id %u\n", app_id);
	return app_id;
}

static int fpc_ta_send(struct fpc_tee *f, struct fpc_tee_cmd *c)
{
	void *req __free(qcom_tzmem) = NULL;
	void *rsp __free(qcom_tzmem) = NULL;

	if (!f->app_id)
		return -ENODEV;
	if (!c->req_len || c->req_len > FPC_MSG_MAX || c->rsp_len > FPC_MSG_MAX)
		return -EINVAL;

	req = qcom_tzmem_alloc(f->pool, c->req_len, GFP_KERNEL);
	rsp = qcom_tzmem_alloc(f->pool, c->rsp_len ?: 1, GFP_KERNEL);
	if (!req || !rsp)
		return -ENOMEM;

	if (copy_from_user(req, u64_to_user_ptr(c->req), c->req_len))
		return -EFAULT;

	int ret = qcom_scm_qseecom_app_send(f->app_id, req, c->req_len,
					    rsp, c->rsp_len ?: 1);
	if (ret)
		return ret;

	if (c->rsp_len &&
	    copy_to_user(u64_to_user_ptr(c->rsp), rsp, c->rsp_len))
		return -EFAULT;
	return 0;
}

/*
 * One FPC "TAC" exchange, the same shape as the vendor HAL's fpc_tac_transfer():
 * the command lives in a separate shared buffer; the 0x40-byte QSEECOM request
 * carries {u32 shared_len, u32 shared_phys} (QSEECom_send_modified_cmd patches
 * the physical address at offset 4) and the TA answers with an s32 status at
 * the start of the 0x40-byte response. The shared buffer is copied back.
 */
#define FPC_TAC_MSG	0x40

static int fpc_ta_tac(struct fpc_tee *f, struct fpc_tee_tac *t)
{
	void *req __free(qcom_tzmem) = NULL;
	void *rsp __free(qcom_tzmem) = NULL;
	void *shm __free(qcom_tzmem) = NULL;
	size_t len = PAGE_ALIGN(t->len);
	phys_addr_t pa;
	int ret;

	if (!f->app_id)
		return -ENODEV;
	if (!t->len || t->len > FPC_TAC_MAX)
		return -EINVAL;

	req = qcom_tzmem_alloc(f->pool, FPC_TAC_MSG, GFP_KERNEL);
	rsp = qcom_tzmem_alloc(f->pool, FPC_TAC_MSG, GFP_KERNEL);
	shm = qcom_tzmem_alloc(f->pool, len, GFP_KERNEL);
	if (!req || !rsp || !shm)
		return -ENOMEM;
	pa = qcom_tzmem_to_phys(shm);
	if (upper_32_bits(pa)) {
		dev_err(f->dev, "TAC buffer %pa above 4 GiB\n", &pa);
		return -ENOMEM;
	}

	memset(shm, 0, len);
	if (copy_from_user(shm, u64_to_user_ptr(t->buf), t->len))
		return -EFAULT;
	memset(req, 0, FPC_TAC_MSG);
	memset(rsp, 0, FPC_TAC_MSG);
	((u32 *)req)[0] = len;
	((u32 *)req)[1] = lower_32_bits(pa);

	ret = qcom_scm_qseecom_app_send(f->app_id, req, FPC_TAC_MSG, rsp, FPC_TAC_MSG);
	if (ret)
		return ret;
	t->status = ((s32 *)rsp)[0];
	if (copy_to_user(u64_to_user_ptr(t->buf), shm, t->len))
		return -EFAULT;
	return 0;
}

static int fpc_set_power(struct fpc_tee *f, bool on)
{
	int ret;

	if (!f->vcc)
		return -ENODEV;
	if (on == f->powered)
		return 0;
	if (on) {
		ret = regulator_enable(f->vcc);
		if (ret)
			return ret;
	} else {
		regulator_disable(f->vcc);
	}
	f->powered = on;
	return 0;
}

static irqreturn_t fpc_irq(int irq, void *data)
{
	struct fpc_tee *f = data;

	atomic_set(&f->irq_pending, 1);
	wake_up_interruptible(&f->irq_wait);
	return IRQ_HANDLED;
}

static long fpc_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	/* misc_open() sets file->private_data to our embedded miscdevice */
	struct fpc_tee *f = container_of(file->private_data, struct fpc_tee, misc);
	void __user *uarg = (void __user *)arg;
	int ival, ret;

	guard(mutex)(&f->lock);

	switch (cmd) {
	case FPC_TEE_IOC_POWER:
		if (get_user(ival, (int __user *)uarg))
			return -EFAULT;
		return fpc_set_power(f, !!ival);
	case FPC_TEE_IOC_RESET:
		if (get_user(ival, (int __user *)uarg))
			return -EFAULT;
		if (!f->reset)
			return -ENODEV;
		/* asserted (ival != 0) = in reset; DT lines are flagged active-low,
		 * the fallback line is driven raw (low = in reset) */
		if (f->reset_raw)
			gpiod_set_raw_value_cansleep(f->reset, !ival);
		else
			gpiod_set_value_cansleep(f->reset, !!ival);
		fsleep(FPC_RESET_SETTLE_US);
		return 0;
	case FPC_TEE_IOC_LOAD:
		/* returns the app id (>0) on success, so userspace sees it */
		return fpc_ta_load(f);
	case FPC_TEE_IOC_UNLOAD:
		if (!f->app_id)
			return 0;
		ret = qcom_scm_qseecom_app_unload(f->app_id);
		if (!ret)
			f->app_id = 0;
		return ret;
	case FPC_TEE_IOC_SEND: {
		struct fpc_tee_cmd c;

		if (copy_from_user(&c, uarg, sizeof(c)))
			return -EFAULT;
		return fpc_ta_send(f, &c);
	}
	case FPC_TEE_IOC_TAC: {
		struct fpc_tee_tac t;

		if (copy_from_user(&t, uarg, sizeof(t)))
			return -EFAULT;
		ret = fpc_ta_tac(f, &t);
		if (ret)
			return ret;
		return put_user(t.status, &((struct fpc_tee_tac __user *)uarg)->status);
	}
	case FPC_TEE_IOC_WAIT_IRQ:
		if (get_user(ival, (int __user *)uarg))
			return -EFAULT;
		if (f->irq <= 0)
			return -ENODEV;
		if (f->irq_gpio) {
			/* like the vendor HAL's fpc_irq_wait(): wait for the line to be
			 * HIGH (finger detected after an arm), not for a stale edge */
			atomic_set(&f->irq_pending, 0);
			ret = wait_event_interruptible_timeout(f->irq_wait,
				gpiod_get_raw_value_cansleep(f->irq_gpio) == 1,
				msecs_to_jiffies(ival));
			if (ret < 0)
				return ret;
			return ret ? 0 : -ETIMEDOUT;
		}
		if (atomic_xchg(&f->irq_pending, 0))
			return 0;
		ret = wait_event_interruptible_timeout(f->irq_wait,
			atomic_xchg(&f->irq_pending, 0),
			msecs_to_jiffies(ival));
		if (ret < 0)
			return ret;		/* -ERESTARTSYS */
		return ret ? 0 : -ETIMEDOUT;
	}
	return -ENOTTY;
}

static const struct file_operations fpc_fops = {
	.owner = THIS_MODULE,
	.unlocked_ioctl = fpc_ioctl,
};

/*
 * Fallback wiring when the DT node carries only the compatible (as on the
 * current nio DT): the stock board uses tlmm gpio119 for the sensor reset
 * (active low) and gpio23 for the finger interrupt (rising). -1 disables.
 */
static int fallback_reset_gpio = 119;
module_param(fallback_reset_gpio, int, 0444);
static int fallback_irq_gpio = 23;
module_param(fallback_irq_gpio, int, 0444);

static struct gpio_desc *fpc_tlmm_gpio(struct device *dev, int hw, unsigned long flags,
				       const char *label)
{
	struct gpio_device *gdev __free(gpio_device_put) = NULL;
	struct gpio_desc *desc;
	int num, ret;

	gdev = gpio_device_find_by_label("f100000.pinctrl");
	if (!gdev)
		return ERR_PTR(-EPROBE_DEFER);
	desc = gpio_device_get_desc(gdev, hw);
	if (IS_ERR(desc))
		return desc;
	num = desc_to_gpio(desc);
	ret = devm_gpio_request_one(dev, num, flags, label);
	if (ret)
		return ERR_PTR(ret);
	return gpio_to_desc(num);
}

static int fpc_fallback_wiring(struct platform_device *pdev, struct fpc_tee *f)
{
	struct device *dev = &pdev->dev;
	struct gpio_desc *d;

	if (!f->reset && fallback_reset_gpio >= 0) {
		/* pulse reset, then leave the sensor running */
		d = fpc_tlmm_gpio(dev, fallback_reset_gpio, GPIOF_OUT_INIT_LOW, "fpc-reset");
		if (IS_ERR(d))
			return dev_err_probe(dev, PTR_ERR(d), "fallback reset gpio%d\n",
					     fallback_reset_gpio);
		fsleep(FPC_RESET_SETTLE_US);
		gpiod_set_raw_value_cansleep(d, 1);
		fsleep(FPC_RESET_SETTLE_US);
		f->reset = d;
		f->reset_raw = true;
	}
	if (f->irq <= 0 && fallback_irq_gpio >= 0) {
		d = fpc_tlmm_gpio(dev, fallback_irq_gpio, GPIOF_IN, "fpc-irq");
		if (IS_ERR(d))
			return dev_err_probe(dev, PTR_ERR(d), "fallback irq gpio%d\n",
					     fallback_irq_gpio);
		f->irq_gpio = d;
		f->irq = gpiod_to_irq(d);
		if (f->irq < 0)
			return dev_err_probe(dev, f->irq, "fallback irq\n");
	}
	return 0;
}

/*
 * QSEE app log: TZ copies trusted-app log output (the FPC TA is a debug build
 * and logs a lot) into a ring buffer registered with QSEE_OS/APP_MGR cmd 6,
 * as downstream tz_log.c does: {u16 wrap, u16 offset} then the text.
 * Read it from /sys/.../qsee_log.
 */
#define FPC_QSEE_LOG_SIZE	0x8000
static bool qsee_log = true;
module_param(qsee_log, bool, 0444);

static void fpc_qsee_log_register(struct fpc_tee *f)
{
	struct arm_smccc_res res;
	unsigned long a0;
	void *buf;

	buf = qcom_tzmem_alloc(f->pool, FPC_QSEE_LOG_SIZE, GFP_KERNEL);
	if (!buf)
		return;
	memset(buf, 0, FPC_QSEE_LOG_SIZE);
	a0 = ARM_SMCCC_CALL_VAL(ARM_SMCCC_STD_CALL, ARM_SMCCC_SMC_64,
				FPC_QSEE_OWNER_QSEE_OS, (FPC_QSEE_SVC_APP_MGR << 8) | 6);
	fpc_smc(a0, 0x22, qcom_tzmem_to_phys(buf), FPC_QSEE_LOG_SIZE, 0, 0,
		QCOM_SCM_VMID_HLOS, &res);
	dev_info(f->dev, "QSEE log buffer register: a0 %ld a1 %#lx\n", (long)res.a0, res.a1);
	if (res.a0 || res.a1) {
		qcom_tzmem_free(buf);
		return;
	}
	f->qsee_log = buf;
}

static ssize_t qsee_log_show(struct device *dev, struct device_attribute *attr, char *out)
{
	struct fpc_tee *f = dev_get_drvdata(dev);
	const size_t cap = FPC_QSEE_LOG_SIZE - 4;
	const u8 *text;
	u16 wrap, off;
	size_t n = 0, i, start, len;

	if (!f->qsee_log)
		return -ENODEV;
	wrap = READ_ONCE(((u16 *)f->qsee_log)[0]);
	off = READ_ONCE(((u16 *)f->qsee_log)[1]);
	text = (const u8 *)f->qsee_log + 4;
	/* newest PAGE_SIZE bytes of the ring, oldest first */
	len = wrap ? cap : off;
	if (len > PAGE_SIZE - 1)
		len = PAGE_SIZE - 1;
	start = (off + cap - len) % cap;
	for (i = 0; i < len; i++) {
		u8 c = text[(start + i) % cap];

		if (c)
			out[n++] = c;
	}
	if (!n)
		n = sysfs_emit(out, "(empty: wrap %u off %u, head %*ph)\n", wrap, off, 32,
			       (const u8 *)f->qsee_log);
	return n;
}
static DEVICE_ATTR_RO(qsee_log);

/*
 * QUPv3 firmware PIL. On stock the UEFI GpiDxe driver loads the qupfw partition
 * (qupv3fw.elf) through TZ PAS before Linux: PAS_INIT_IMAGE(0x13, metadata),
 * MEM_SETUP, AUTH_AND_RESET(0x13), then SHUTDOWN(0x13) ("TZ_PIL_UNLOCK_XPU") to
 * release the image memory. TZ programs the SE firmware of the serial engines
 * it owns -- including SE14, the fingerprint SPI. Our boot chain never runs
 * UEFI, so without this the TA's qsee_spi on SE14 has no protocol firmware.
 * (Linux's own SEs get their firmware from geni-se itself.)
 */
#define FPC_QUP_PAS_ID		0x13
static bool qup_pil = true;
module_param(qup_pil, bool, 0444);
static char *qup_fw = "qcom/sm8250/nio/qupv3fw.elf";
module_param(qup_fw, charp, 0444);

static int fpc_qup_pil(struct device *dev)
{
	const struct firmware *fw;
	phys_addr_t reloc;
	dma_addr_t pa;
	ssize_t size;
	void *mem;
	int ret, sret;

	ret = request_firmware(&fw, qup_fw, dev);
	if (ret)
		return ret;
	size = qcom_mdt_get_size(fw);
	if (size <= 0) {
		ret = size ?: -EINVAL;
		goto out_fw;
	}
	size = PAGE_ALIGN(size);
	mem = dma_alloc_coherent(dev, size, &pa, GFP_KERNEL);
	if (!mem) {
		ret = -ENOMEM;
		goto out_fw;
	}
	ret = qcom_mdt_load(dev, fw, qup_fw, FPC_QUP_PAS_ID, mem, pa, size, &reloc);
	dev_info(dev, "qupfw: mdt load at %pad+%#zx: %d\n", &pa, size, ret);
	if (ret)
		goto out_leak;	/* TZ may hold the region: never free it */
	ret = qcom_scm_pas_auth_and_reset(FPC_QUP_PAS_ID);
	dev_info(dev, "qupfw: auth_and_reset: %d\n", ret);
	sret = qcom_scm_pas_shutdown(FPC_QUP_PAS_ID);
	dev_info(dev, "qupfw: shutdown (unlock): %d\n", sret);
	if (!sret)
		dma_free_coherent(dev, size, mem, pa);
out_leak:
	release_firmware(fw);
	return ret;
out_fw:
	release_firmware(fw);
	return ret;
}

static int fpc_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct fpc_tee *f;
	int ret;

	f = devm_kzalloc(dev, sizeof(*f), GFP_KERNEL);
	if (!f)
		return -ENOMEM;
	f->dev = dev;
	mutex_init(&f->lock);
	init_waitqueue_head(&f->irq_wait);
	atomic_set(&f->irq_pending, 0);

	f->pool = qcom_scm_get_tzmem_pool();
	if (!f->pool)
		return dev_err_probe(dev, -EPROBE_DEFER, "no QSEECOM TZ memory pool\n");

	/* The sensor rail, reset line and interrupt are optional: loading and
	 * messaging the TA (the decisive bring-up step) needs none of them, so a
	 * minimal DT node (compatible only) is enough to probe and expose
	 * /dev/fpc_tee. Scanning a finger needs them; POWER/RESET/WAIT_IRQ then
	 * return -ENODEV until they are wired up. */
	f->vcc = devm_regulator_get_optional(dev, "vcc");
	if (IS_ERR(f->vcc)) {
		if (PTR_ERR(f->vcc) == -EPROBE_DEFER)
			return -EPROBE_DEFER;
		f->vcc = NULL;
	}

	f->reset = devm_gpiod_get_optional(dev, "reset", GPIOD_OUT_LOW);
	if (IS_ERR(f->reset))
		return dev_err_probe(dev, PTR_ERR(f->reset), "reset gpio\n");

	f->irq = platform_get_irq_optional(pdev, 0);
	ret = fpc_fallback_wiring(pdev, f);
	if (ret)
		return ret;
	if (f->irq > 0) {
		ret = devm_request_threaded_irq(dev, f->irq, NULL, fpc_irq,
						IRQF_ONESHOT | IRQF_TRIGGER_RISING | IRQF_TRIGGER_FALLING,
						"fpc1541", f);
		if (ret)
			return dev_err_probe(dev, ret, "irq\n");
	}

	platform_set_drvdata(pdev, f);

	if (qup_pil) {
		ret = fpc_qup_pil(dev);
		if (ret)
			dev_warn(dev, "QUP firmware PIL failed: %d\n", ret);
	}

	if (qsee_log) {
		fpc_qsee_log_register(f);
		if (f->qsee_log && device_create_file(dev, &dev_attr_qsee_log))
			dev_warn(dev, "qsee_log attribute\n");
	}

	f->misc.minor = MISC_DYNAMIC_MINOR;
	f->misc.name = "fpc_tee";
	f->misc.fops = &fpc_fops;
	f->misc.parent = dev;
	ret = misc_register(&f->misc);
	if (ret)
		return ret;

	dev_info(dev, "FPC fingerprint transport ready (/dev/fpc_tee)\n");
	return 0;
}

static void fpc_remove(struct platform_device *pdev)
{
	struct fpc_tee *f = platform_get_drvdata(pdev);

	misc_deregister(&f->misc);
	if (f->qsee_log)
		device_remove_file(&pdev->dev, &dev_attr_qsee_log);
	/* the QSEE log buffer stays registered with TZ: never free it */
	scoped_guard(mutex, &f->lock) {
		if (f->app_id)
			qcom_scm_qseecom_app_unload(f->app_id);
		fpc_set_power(f, false);
	}
}

static const struct of_device_id fpc_of_match[] = {
	{ .compatible = "motorola,fpc1541-tee" },
	{ }
};
MODULE_DEVICE_TABLE(of, fpc_of_match);

static struct platform_driver fpc_driver = {
	.probe = fpc_probe,
	.remove = fpc_remove,
	.driver = {
		.name = "fpc1541_tee",
		.of_match_table = fpc_of_match,
	},
};
module_platform_driver(fpc_driver);

MODULE_DESCRIPTION("FPC fingerprint TEE transport for the Motorola nio");
MODULE_LICENSE("GPL");
