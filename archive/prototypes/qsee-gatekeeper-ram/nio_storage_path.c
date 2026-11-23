// SPDX-License-Identifier: GPL-2.0
/*
 * One-shot nio Gatekeeper and FPC authorization proof on a fresh development
 * boot. Files, a disposable credential and its token live only in RAM. Do not
 * use as a service: raw SCM calls here lack the production SCM lock and the
 * stock GPFS daemon supports more operations than this diagnostic.
 */
#include <linux/arm-smccc.h>
#include <linux/unaligned.h>
#include <linux/firmware/qcom/qcom_scm.h>
#include <linux/firmware/qcom/qcom_tzmem.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/random.h>
#include <linux/sizes.h>
#include <linux/slab.h>

#define LISTENER_LEN 0x7e000u

struct scratch_file {
	char path[256];
	u32 size;
	u8 bytes[SZ_64K];
};

static void gpfs(__le32 *message, struct scratch_file *files, unsigned int count)
{
	u32 opcode = le32_to_cpu(message[0]);
	const char *path = (const char *)message + 4;
	u32 offset = le32_to_cpu(message[65]);
	u32 size = le32_to_cpu(message[66]);
	unsigned int i, empty = count;
	int status = EINVAL;
	u32 transferred = 0;

	if (opcode == 12) {
		message[1] = cpu_to_le32(2);
		message[2] = 0;
		return;
	}
	if ((opcode < 8 || opcode > 10) || !*path || strnlen(path, 256) == 256)
		goto done;
	for (i = 0; i < count; i++) {
		if (!files[i].path[0] && empty == count)
			empty = i;
		if (!strcmp(files[i].path, path))
			break;
	}
	switch (opcode) {
	case 8:
		if (i == count) {
			status = ENOENT;
			break;
		}
		if (offset < files[i].size)
			transferred = min3(size, files[i].size - offset, LISTENER_LEN - 12u);
		if (transferred)
			memcpy((u8 *)message + 12, files[i].bytes + offset, transferred);
		status = 0;
		break;
	case 9:
		pr_info("nio-storage: GPFS RAM write offset=%u bytes=%u\n", offset, size);
		if (i == count)
			i = empty;
		if (i == count || size > LISTENER_LEN - 272 || offset > sizeof(files[i].bytes) || size > sizeof(files[i].bytes) - offset) {
			status = ENOSPC;
			break;
		}
		strscpy(files[i].path, path, sizeof(files[i].path));
		memcpy(files[i].bytes + offset, (u8 *)message + 272, size);
		files[i].size = max(files[i].size, offset + size);
		transferred = size;
		status = 0;
		break;
	case 10:
		if (i == count) {
			status = ENOENT;
			break;
		}
		memzero_explicit(&files[i], sizeof(files[i]));
		status = 0;
		break;
	}
done:
	message[1] = cpu_to_le32(status);
	message[2] = cpu_to_le32(transferred);
}

static void qsee(unsigned long fid, unsigned long arginfo, unsigned long a2,
		 unsigned long a3, unsigned long a4, unsigned long a5,
		 struct arm_smccc_res *res)
{
	struct arm_smccc_quirk quirk = { .id = ARM_SMCCC_QUIRK_QCOM_A6 };

	do {
		arm_smccc_smc_quirk(fid, arginfo, a2, a3, a4, a5, quirk.state.a6,
				    3, res, &quirk);
		if (res->a0 == 1)
			fid = res->a1;
	} while (res->a0 == 1);
}

/* User-supplied challenge from the running FPC app. */
static unsigned long long fp_challenge;
module_param(fp_challenge, ullong, 0400);
static unsigned int fingerprint_app_id;
module_param(fingerprint_app_id, uint, 0400);

static int fpc_auth_message(u32 app_id, u32 command, void *request,
			    void *response, void *message, const u8 *data, u32 len)
{
	__le32 *words = message;
	phys_addr_t phys = qcom_tzmem_to_phys(message);
	int status;

	if (!phys || upper_32_bits(phys) || len > SZ_4K - 12)
		return -EINVAL;
	memset(request, 0, 64);
	memset(response, 0, 64);
	words[0] = cpu_to_le32(3);
	words[1] = cpu_to_le32(command);
	words[2] = cpu_to_le32(len);
	memcpy((u8 *)message + 12, data, len);
	put_unaligned_le32(12 + len, request);
	put_unaligned_le32(lower_32_bits(phys), (u8 *)request + 4);
	status = qcom_scm_qseecom_app_send(app_id, request, 64, response, 64);
	memzero_explicit(message, 12 + len);
	return status ?: *(s32 *)response;
}

static int send_test(u32 app_id, void *request, size_t request_len, void *response,
		     __le64 *extra, const u32 *ids, void **listeners,
		     unsigned int n_ids, struct scratch_file *files)
{
	struct arm_smccc_res res;
	unsigned int i, j;

	memset(response, 0, SZ_4K);
	qsee(0x70000001, 0x885, app_id, qcom_tzmem_to_phys(request), request_len,
	     qcom_tzmem_to_phys(extra), &res);
	for (i = 0; i < 128 && !res.a0 && res.a1 == 1 && res.a2 == 0xee02; i++) {
		u32 transport_status = U32_MAX;

		for (j = 0; j < n_ids; j++) {
			if (res.a3 == ids[j] && listeners[j] && ids[j] == 0x7000) {
				gpfs(listeners[j], files, 12);
				transport_status = 0;
				break;
			}
		}
		qsee(0x32000203, 2, res.a3, transport_status, 0, 0, &res);
	}
	if (res.a0 || res.a1)
		return -EIO;
	return *(s32 *)response;
}

static bool cbor_value(const u8 **p, const u8 *end, u8 major, u64 *value)
{
	u8 type;
	unsigned int len;

	if (*p == end)
		return false;
	type = *(*p)++;
	if (type >> 5 != major)
		return false;
	type &= 31;
	if (type < 24) {
		*value = type;
		return true;
	}
	if (type > 27)
		return false;
	len = 1U << (type - 24);
	if (end - *p < len)
		return false;
	*value = 0;
	for (; len; len--)
		*value = *value << 8 | *(*p)++;
	return true;
}

static bool find_test_field(const void *response, u64 id, u8 major, u64 *value,
			    const u8 **data)
{
	const u8 *p = (const u8 *)response + 8, *end;
	u32 size = le32_to_cpup((const __le32 *)response + 1);
	u64 n, key;
	u8 field_type;

	if (size > SZ_4K - 8)
		return false;
	end = p + size;
	if (!cbor_value(&p, end, 5, &n) || n > 32)
		return false;
	while (n--) {
		if (!cbor_value(&p, end, 0, &key) || p == end)
			return false;
		field_type = *p >> 5;
		if ((field_type != 0 && field_type != 2) ||
		    !cbor_value(&p, end, field_type, value))
			return false;
		if (field_type == 2 && *value > end - p)
			return false;
		if (key == id && field_type == major) {
			*data = p;
			return true;
		}
		if (field_type == 2)
			p += *value;
	}
	return false;
}

static int __init nio_storage_path_init(void)
{
	static const u32 ids[] = { 0x2000, 0x3000, 0xa, 0x7000 };
	struct qcom_tzmem_pool *pool = qcom_scm_get_tzmem_pool();
	const struct qcom_tzmem_pool_config config = {
		.policy = QCOM_TZMEM_POLICY_ON_DEMAND,
		.max_size = SZ_1M,
	};
	struct qcom_tzmem_pool *listener_pool;
	bool retained = false;
	void *listeners[ARRAY_SIZE(ids)] = {};
	struct arm_smccc_res res;
	u32 app_id;
	unsigned int i, j;
	int status, result = -EIO;
	const u8 *handle;
	u8 hat[69];
	u64 version, challenge, uid, auth_id, auth_type, timestamp, len;
	void *transfer __free(qcom_tzmem) = NULL;
	u8 verify[128];
	u8 *out;
	struct scratch_file *files;
	u8 enroll[48] = { 0x01, 0x10, 0x02, 0, 0xa2, 0x03, 0x1a,
			 0x4d, 0x53, 0, 2, 0x08, 0x58, 0x20 };
	/* Each argument page comes from a TZ-visible pool. */
	void *request __free(qcom_tzmem) = NULL;
	void *response __free(qcom_tzmem) = NULL;
	__le64 *extra __free(qcom_tzmem) = NULL;

	if (!of_machine_is_compatible("motorola,nio") ||
	    !pool || qcom_scm_qseecom_app_get_id("keymaster64", &app_id))
		return -ENODEV;
	if (fingerprint_app_id && (!fp_challenge || fingerprint_app_id == app_id))
		return -EINVAL;
	request = qcom_tzmem_alloc(pool, SZ_4K, GFP_KERNEL);
	response = qcom_tzmem_alloc(pool, SZ_4K, GFP_KERNEL);
	extra = qcom_tzmem_alloc(pool, SZ_4K, GFP_KERNEL);
	transfer = qcom_tzmem_alloc(pool, SZ_4K, GFP_KERNEL);
	if (!request || !response || !extra || !transfer)
		return -ENOMEM;
	files = kvcalloc(12, sizeof(*files), GFP_KERNEL);
	if (!files)
		return -ENOMEM;
	listener_pool = qcom_tzmem_pool_new(&config);
	if (IS_ERR(listener_pool)) {
		kvfree(files);
		return PTR_ERR(listener_pool);
	}

	for (i = 0; i < ARRAY_SIZE(ids); i++) {
		phys_addr_t phys;
		u32 len = (ids[i] == 0x7000 ? LISTENER_LEN : SZ_4K);
		void *buffer = qcom_tzmem_alloc(listener_pool, ids[i] == 0x7000 ? LISTENER_LEN : SZ_4K, GFP_KERNEL | GFP_DMA32);

		if (!buffer)
			break;
		phys = qcom_tzmem_to_phys(buffer);
		if (!phys || phys > U32_MAX - len) {
			pr_info("nio-storage: unable to allocate 32-bit listener buffer\n");
			qcom_tzmem_free(buffer);
			break;
		}
		memset(buffer, 0, len);
		qsee(0x32000201, 0x83, ids[i], phys, len, 0, &res);
		pr_info("nio-storage: register id=%#x scm=%ld status=%ld\n",
			ids[i], res.a0, res.a1);
		if (res.a0 || res.a1) {
			qcom_tzmem_free(buffer);
			break;
		}
		listeners[i] = buffer;
	}

	if (i != ARRAY_SIZE(ids))
		goto unregister;

	/* Test UID and random credential. Retain listener files in RAM only. */
	get_random_bytes(enroll + 14, 32);
	memcpy(request, enroll, 46);
	memset(extra, 0, SZ_4K);
	extra[0] = cpu_to_le64(qcom_tzmem_to_phys(response));
	extra[1] = cpu_to_le64(SZ_4K);
	status = send_test(app_id, request, 46, response, extra, ids, listeners,
			   ARRAY_SIZE(ids), files);
	pr_info("nio-storage: disposable enroll status=%d\n", status);
	if (status || !find_test_field(response, 6, 2, &len, &handle) || !len || len > 64)
		goto clear;
	memcpy(verify, enroll, 11); /* command, map header and UID */
	verify[0] = 2;
	verify[4] = 0xa4;
	out = verify + 11;
	*out++ = 4;
	*out++ = 0x1b;
	for (j = 8; j-- > 0;)
		*out++ = fp_challenge >> (8 * j);
	*out++ = 6;
	*out++ = 0x58;
	*out++ = len;
	memcpy(out, handle, len);
	out += len;
	*out++ = 9;
	*out++ = 0x58;
	*out++ = 32;
	memcpy(out, enroll + 14, 32);
	out += 32;
	memcpy(request, verify, out - verify);
	status = send_test(app_id, request, out - verify, response, extra, ids,
			   listeners, ARRAY_SIZE(ids), files);
	pr_info("nio-storage: disposable verify status=%d\n", status);
	if (status || !find_test_field(response, 11, 0, &version, &handle) ||
	    version || !find_test_field(response, 4, 0, &challenge, &handle) ||
	    challenge != fp_challenge || !find_test_field(response, 12, 0, &uid, &handle) ||
	    !uid || !find_test_field(response, 13, 0, &auth_id, &handle) ||
	    !find_test_field(response, 14, 0, &auth_type, &handle) ||
	    auth_type > U32_MAX || !find_test_field(response, 15, 0, &timestamp, &handle) ||
	    !find_test_field(response, 16, 2, &len, &handle) || len != 32)
		goto clear;
	pr_info("nio-storage: genuine Gatekeeper token has matching challenge and 32-byte MAC\n");
	if (!fingerprint_app_id) {
		result = 0;
		goto clear;
	}

	hat[0] = version;
	put_unaligned_le64(challenge, hat + 1);
	put_unaligned_le64(uid, hat + 9);
	put_unaligned_le64(auth_id, hat + 17);
	put_unaligned_le32(auth_type, hat + 25);
	put_unaligned_le64(timestamp, hat + 29);
	memcpy(hat + 37, handle, 32);

	/* As in the stock HAL, relay the Keymaster key blob directly to FPC. */
	memset(request, 0, 64);
	put_unaligned_le32(0x205, request);
	put_unaligned_le32(2, (u8 *)request + 4);
	extra[1] = cpu_to_le64(960);
	status = send_test(app_id, request, 64, response, extra, ids, listeners,
			   ARRAY_SIZE(ids), files);
	if (!status) {
		u32 offset = get_unaligned_le32((u8 *)response + 4);
		u32 size = get_unaligned_le32((u8 *)response + 8);

		if (offset >= 12 && offset <= 960 && size && size <= 960 - offset) {
			status = fpc_auth_message(fingerprint_app_id, 5, request,
						  extra, transfer, (u8 *)response + offset, size);
			pr_info("nio-storage: FPC token key import status=%d\n", status);
			if (!status) {
				status = fpc_auth_message(fingerprint_app_id, 3, request,
							  extra, transfer, hat, sizeof(hat));
				pr_info("nio-storage: FPC enrollment authorization status=%d\n", status);
				if (!status)
					result = 0;
			}
		} else {
			pr_info("nio-storage: invalid Keymaster key response envelope\n");
		}
	} else {
		pr_info("nio-storage: Keymaster key transfer status=%d\n", status);
	}

clear:
	memzero_explicit(hat, sizeof(hat));
	memzero_explicit(verify, sizeof(verify));
	memzero_explicit(enroll, sizeof(enroll));
	memzero_explicit(request, SZ_4K);
	memzero_explicit(response, SZ_4K);

unregister:
	for (i = ARRAY_SIZE(ids); i-- > 0;) {
		if (!listeners[i])
			continue;
		qsee(0x32000202, 1, ids[i], 0, 0, 0, &res);
		pr_info("nio-storage: unregister id=%#x scm=%ld status=%ld\n",
			ids[i], res.a0, res.a1);
		if (!res.a0 && !res.a1)
			qcom_tzmem_free(listeners[i]);
		else
			retained = true;
	}
	if (!retained)
		qcom_tzmem_pool_free(listener_pool);
	kvfree_sensitive(files, 12 * sizeof(*files));
	return result;
}

static void __exit nio_storage_path_exit(void) {}
module_init(nio_storage_path_init);
module_exit(nio_storage_path_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Test nio Gatekeeper and FPC authorization using an isolated RAM store");
