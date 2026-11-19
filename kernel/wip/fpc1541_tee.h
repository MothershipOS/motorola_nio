/* SPDX-License-Identifier: GPL-2.0 */
/*
 * fpc1541_tee: userspace interface to the nio's FPC fingerprint sensor.
 *
 * The sensor is driven entirely from inside the secure world (FPC's
 * fpctzfingerprint Trusted Application): the normal world never touches the SPI
 * bus, which TZ reserves. This module is only the transport -- it powers and
 * resets the sensor, waits on its interrupt, loads the (vendor-signed) TA, and
 * passes opaque command buffers between a userspace service and the TA. All
 * fingerprint logic (enrol, identify, templates) lives in that service and the
 * TA; nothing here interprets the command bytes.
 */
#ifndef _UAPI_FPC1541_TEE_H
#define _UAPI_FPC1541_TEE_H

#include <linux/ioctl.h>
#include <linux/types.h>

/**
 * struct fpc_tee_cmd - one request/response exchange with the TA.
 * @req:     user pointer to the request bytes (opaque to the kernel).
 * @req_len: length of the request.
 * @rsp:     user pointer to where the response is written.
 * @rsp_len: size of the response buffer; the TA writes up to this many bytes.
 */
struct fpc_tee_cmd {
	__u64 req;
	__u32 req_len;
	__u64 rsp;
	__u32 rsp_len;
};

/* one TAC exchange (see fpc_ta_tac): buf is the command buffer, updated in
 * place; status is the TA's s32 result */
struct fpc_tee_tac {
	__u64 buf;
	__u32 len;
	__s32 status;
};

#define FPC_TEE_IOC_MAGIC	'f'

/* Power the sensor rail on (arg != 0) or off (arg == 0). */
#define FPC_TEE_IOC_POWER	_IOW(FPC_TEE_IOC_MAGIC, 1, int)
/* Assert (arg != 0) or release (arg == 0) the reset line, then settle. */
#define FPC_TEE_IOC_RESET	_IOW(FPC_TEE_IOC_MAGIC, 2, int)
/* Load cmnlib + the TA; returns the loaded app id (>0) or a negative errno. */
#define FPC_TEE_IOC_LOAD	_IO(FPC_TEE_IOC_MAGIC, 3)
/* Unload the TA. */
#define FPC_TEE_IOC_UNLOAD	_IO(FPC_TEE_IOC_MAGIC, 4)
/* Send one request to the TA and read its response. */
#define FPC_TEE_IOC_SEND	_IOWR(FPC_TEE_IOC_MAGIC, 5, struct fpc_tee_cmd)
/* Wait up to arg milliseconds for a sensor interrupt; 0 = already pending. */
#define FPC_TEE_IOC_WAIT_IRQ	_IOW(FPC_TEE_IOC_MAGIC, 6, int)
#define FPC_TEE_IOC_TAC		_IOWR(FPC_TEE_IOC_MAGIC, 7, struct fpc_tee_tac)

#endif /* _UAPI_FPC1541_TEE_H */
