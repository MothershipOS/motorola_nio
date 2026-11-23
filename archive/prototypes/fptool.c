/* fptool: bring-up client for the FPC TA via /dev/fpc_tee (FPC_TEE_IOC_TAC).
 * Command layouts follow the vendor HAL's fpc_tee_* builders. */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include "fpc1541_tee.h"

#define MAIN_LEN 0x1490
static int fd;

static int check_status(const char *stage, int status)
{
	if (!status) return 0;
	fprintf(stderr, "%s failed: %d; stopping before further TA commands\n", stage, status);
	return -1;
}
static uint8_t mbuf[MAIN_LEN];

static int tac(void *buf, uint32_t len)
{
	struct fpc_tee_tac t = { .buf = (uintptr_t)buf, .len = len };
	if (ioctl(fd, FPC_TEE_IOC_TAC, &t) < 0) { perror("TAC"); return -1000; }
	return t.status;
}
static uint32_t *cmd(uint32_t group, uint32_t c)
{
	uint32_t *w = (uint32_t *)mbuf;
	memset(mbuf, 0, sizeof(mbuf));
	w[0] = group; w[1] = c;
	return w;
}
/* sensor_command() status decode: FPC packs errors in bits 20..25 */
static int fpc_err(int s)
{
	unsigned u = s, k = u >> 26 & 0x1f;
	if (k && k != 0x1f && s <= 0) return -(int)(u >> 20 & 0x3f);
	return s;
}
static int sensor(uint32_t c) { cmd(10, c); return fpc_err(tac(mbuf, MAIN_LEN)); }
static int wait_irq(int ms) { return ioctl(fd, FPC_TEE_IOC_WAIT_IRQ, &ms); }

static int finger_capture(const char *what, int timeout_ms)
{
	int quiet = 0;
	for (;;) {
		int z = 1; ioctl(fd, FPC_TEE_IOC_WAIT_IRQ, &z);	/* drain a stale edge */
		int s = sensor(3);		/* arm finger-down detect */
		if (s) { printf("arm finger-down: %d\n", s); return s; }
		if (!quiet) { printf("%s: touch the sensor...\n", what); quiet = 1; }
		if (wait_irq(timeout_ms)) { perror("wait irq"); return -1; }
		s = sensor(4);			/* capture */
		if (s == 3) { usleep(20000); continue; }	/* no/unstable finger: re-arm */
		printf("capture: %d (%s)\n", s, s == 0 ? "ok" : s == 1 ? "qualify, retry" : "retry");
		if (s == 0) return 0;
		if (s < 0) return s;
	}
}

static int collect_enrolment(int timeout_ms, uint32_t *id)
{
	uint32_t *w;
	int s;

	for (int remaining = 1; remaining > 0;) {
		if (finger_capture("enrol", timeout_ms)) { sensor(5); return 1; }
		w = cmd(0xb, 2); s = tac(mbuf, MAIN_LEN);
		remaining = w[2];
		printf("enrol step: %d remaining %d\n", s, remaining);
		/* Positive statuses can report progress. Only negative
		 * statuses stop sample collection. */
		if (s < 0) { check_status("enrol", s); sensor(5); return 1; }
		/* wait for the finger to lift before the next sample */
		if (remaining > 0) {
			int z = 1; ioctl(fd, FPC_TEE_IOC_WAIT_IRQ, &z);
			if (sensor(2) == 0) { printf("lift finger\n"); fflush(stdout); wait_irq(10000); }
		}
		sensor(5); usleep(300000);
	}
	w = cmd(0xb, 3); s = tac(mbuf, MAIN_LEN); printf("end_enrol: %d id %#x\n", s, w[2]);
	if (check_status("end_enrol", s) || !w[2]) { sensor(5); return 1; }
	*id = w[2];
	return 0;
}

static int match_enrolled(uint32_t id)
{
	puts("Enrollment finished. Lift your finger, then touch once more to test matching.");
	sensor(5);
	usleep(1200000);
	if (finger_capture("match", 30000)) { sensor(5); return 1; }

	uint32_t *w = cmd(0xb, 4);
	int status = tac(mbuf, MAIN_LEN);
	int matched = !status && w[2] == id;
	printf("match: %s (status %d)\n", matched ? "same finger" : "no match", status);
	int sleep_status = sensor(5);
	return !matched || !!sleep_status;
}

int main(int argc, char **argv)
{
	const char *op = argc > 1 ? argv[1] : "info";
	uint32_t *w;
	int s, id;

	setvbuf(stdout, NULL, _IOLBF, 0);
	if (strcmp(op, "info") && strcmp(op, "build-info") && strcmp(op, "challenge") &&
	    strcmp(op, "talog") && strcmp(op, "raw") && strcmp(op, "enrol") &&
	    strcmp(op, "test") && strcmp(op, "identify") && strcmp(op, "capture") &&
	    strcmp(op, "collect-authorized")) {
		fprintf(stderr, "usage: fptool [info|build-info|challenge|capture|talog|raw GROUP CMD [WORDS...]|enrol|test|identify|collect-authorized]\n");
		return 2;
	}
	if (!strcmp(op, "raw") && (argc < 4 || argc - 4 > MAIN_LEN / 4 - 2)) {
		fprintf(stderr, "raw needs GROUP CMD and at most %d payload words\n", MAIN_LEN / 4 - 2);
		return 2;
	}
	fd = open("/dev/fpc_tee", O_RDWR);
	if (fd < 0) { perror("/dev/fpc_tee"); return 1; }
	id = ioctl(fd, FPC_TEE_IOC_LOAD);
	printf("load: %d (%s)\n", id, id < 0 ? strerror(errno) : "app id");
	if (id < 0) return 1;
	if (!strcmp(op, "collect-authorized")) {
		/* The caller already selected a disposable group, authorized and
		 * started enrollment. Leave that TA state intact. */
		uint32_t enrolled_id;
		if (collect_enrolment(30000, &enrolled_id)) return 1;
		return match_enrolled(enrolled_id);
	}

	if (!strcmp(op, "talog")) {
		static uint8_t b[0x4000 + 0xc]; uint32_t *bw = (uint32_t *)b;
		bw[0] = 0xc; bw[1] = 0; bw[2] = argc > 2 ? strtoul(argv[2],0,0) : 0x4000;
		s = tac(b, sizeof(b));
		printf("ta log: %d len %u\n", s, bw[2]);
		if (s == 0 && bw[2] <= 0x4000) fwrite(b + 0xc, 1, bw[2], stdout);
		return s != 0;
	}
	if (!strcmp(op, "raw") && argc >= 4) {
		w = cmd(strtoul(argv[2], 0, 0), strtoul(argv[3], 0, 0));
		for (int i = 4; i < argc; i++) w[i - 2] = strtoul(argv[i], 0, 0);
		s = tac(mbuf, MAIN_LEN);
		printf("raw %s %s: status %d (%#x) err %d\n", argv[2], argv[3], s, s, fpc_err(s));
		for (int i = 0; i < 12; i++) printf(" %08x", w[i]);
		putchar('\n');
		return s != 0;
	}
	/* build info: own 0x418 buffer, {0xc, 1}, +0x14 = 0x400 */
	{
		static uint8_t b[0x418]; uint32_t *bw = (uint32_t *)b;
		bw[0] = 0xc; bw[1] = 1; bw[5] = 0x400;
		s = tac(b, sizeof(b));
		printf("build_info: %d\n", s);
		if (check_status("build_info", s)) return 1;
		for (int i = 0x18; i < 0x418 && b[i]; i++) putchar(b[i] >= 32 && b[i] < 127 ? b[i] : '.');
		putchar('\n');
	}
	if (!strcmp(op, "build-info")) return 0;
	if (!strcmp(op, "challenge")) {
		w = cmd(3, 2); s = tac(mbuf, MAIN_LEN);
		if (check_status("get_enrol_challenge", s)) return 1;
		printf("enrol challenge: %08x%08x\n", w[3], w[2]);
		return 0;
	}
	s = sensor(0); printf("sensor_init: %d\n", s);
	/* A failed init leaves the TA unable to accept bio commands (NULL
	 * dereference in secure world, requiring a reboot). Do not continue. */
	if (check_status("sensor_init", s)) return 1;
	w = cmd(6, 2); s = tac(mbuf, MAIN_LEN);
	printf("sensor_info: %d hw %#x %#x\n", s, ((uint8_t *)w)[8], ((uint8_t *)w)[9]);
	/* Optional diagnostic; only sensor_init gates the biometric commands. */
	if (check_status("sensor_sleep", sensor(5))) return 1;
	if (!strcmp(op, "capture")) {
		int capture = finger_capture("capture", 60000);
		int sleep_status = check_status("sensor_sleep", sensor(5));
		return capture || sleep_status;
	}
	cmd(0xb, 0); s = tac(mbuf, MAIN_LEN); printf("bio_init: %d\n", s);
	if (check_status("bio_init", s)) return 1;
	w = cmd(0xb, 0xa); w[2] = 0; s = tac(mbuf, MAIN_LEN); printf("set_gid 0: %d\n", s);
	if (check_status("set_gid", s)) return 1;
	/* Only the explicit sample-collection test starts with an empty DB.
	 * info/identify must not discard a previously loaded template set. */
	if (!strcmp(op, "enrol") || !strcmp(op, "test")) {
		cmd(0xb, 7); s = tac(mbuf, MAIN_LEN); printf("load_empty_db: %d\n", s);
		if (check_status("load_empty_db", s)) return 1;
	}

	if (!strcmp(op, "enrol") || !strcmp(op, "test")) {
		/* NOTE: the vendor TA requires an authorized enrol (a valid Android
		 * HardwareAuthToken from gatekeeper/keymaster) before it will persist a
		 * template; end_enrol returns FPC_ERROR_STATE without it. That crypto
		 * binding is out of scope here (mship.fingerprint-1.x), so this only
		 * exercises capture/enrol image collection, not template storage. */
		cmd(0xb, 1); s = tac(mbuf, MAIN_LEN); printf("begin_enrol: %d\n", s);
		if (check_status("begin_enrol", s)) return 1;
		uint32_t enrolled_id;
		if (collect_enrolment(300000, &enrolled_id)) return 1;
	}
	if (!strcmp(op, "test") || !strcmp(op, "identify")) {
		for (int n = 0; n < (argc > 2 ? atoi(argv[2]) : 3); n++) {
			if (finger_capture("identify", 300000)) { sensor(5); return 1; }
			w = cmd(0xb, 4); s = tac(mbuf, MAIN_LEN);
			printf("identify: %d -> id %#x coverage %d quality %d  %s\n", s, w[2], w[3], w[4],
			       s == 0 && w[2] ? "MATCH" : "no match");
			if (check_status("identify", s)) { sensor(5); return 1; }
			int z = 1; ioctl(fd, FPC_TEE_IOC_WAIT_IRQ, &z);
			if (sensor(2) == 0) { printf("lift finger\n"); fflush(stdout); wait_irq(10000); }
			sensor(5); usleep(500000);
		}
	}
	w = cmd(0xb, 8); w[2] = 5; s = tac(mbuf, MAIN_LEN);
	if (check_status("finger_ids", s)) { sensor(5); return 1; }
	printf("finger ids: %d count %u:", s, w[2]);
	for (unsigned i = 0; i < w[2] && i < 5; i++) printf(" %#x", w[3 + i]);
	putchar('\n');
	sensor(5);
	return 0;
}
