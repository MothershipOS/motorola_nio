/* Read the UFS RPMB write counter. Sends only the counter-read request. */
#include <fcntl.h>
#include <linux/bsg.h>
#include <scsi/sg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/random.h>
#include <unistd.h>

enum { FRAME_SIZE = 512, NONCE_OFFSET = 484, NONCE_SIZE = 16 };

static int transfer(int fd, int receive, uint8_t region, uint8_t frame[FRAME_SIZE])
{
    uint8_t cdb[12] = { receive ? 0xa2 : 0xb5, 0xec, region, 1, 0, 0, 0, 0, 2, 0 };
    uint8_t sense[64] = {};
    struct sg_io_v4 io = {
        .guard = 'Q',
        .protocol = BSG_PROTOCOL_SCSI,
        .subprotocol = BSG_SUB_PROTOCOL_SCSI_CMD,
        .request_len = sizeof(cdb),
        .request = (uintptr_t)cdb,
        .max_response_len = sizeof(sense),
        .response = (uintptr_t)sense,
        .timeout = 3000,
    };
    if (receive) {
        io.din_xferp = (uintptr_t)frame;
        io.din_xfer_len = FRAME_SIZE;
    } else {
        io.dout_xferp = (uintptr_t)frame;
        io.dout_xfer_len = FRAME_SIZE;
    }
    if (ioctl(fd, SG_IO, &io) < 0) {
        perror("SG_IO");
        return 1;
    }
    if (io.device_status || io.transport_status || io.driver_status ||
        io.din_resid || io.dout_resid) {
        fprintf(stderr, "SCSI failure: device=%x transport=%x driver=%x\n",
                io.device_status, io.transport_status, io.driver_status);
        fprintf(stderr, "opcode=%02x sense=", cdb[0]);
        for (unsigned i = 0; i < io.response_len && i < sizeof(sense); i++) fprintf(stderr, "%02x", sense[i]);
        fputc(10, stderr);
        return 1;
    }
    return 0;
}

int main(int argc, char **argv)
{
    uint8_t frame[FRAME_SIZE] = {};
    uint8_t nonce[NONCE_SIZE];
    if (argc < 2 || argc > 3) {
        fprintf(stderr, "usage: rpmb-read-counter /dev/bsg/<RPMB LUN> [region 0-3]\n");
        return 2;
    }
    unsigned region = 0;
    if (argc == 3) {
        char *end;
        unsigned long parsed = strtoul(argv[2], &end, 10);
        if (end == argv[2] || *end || parsed > 3) {
            fprintf(stderr, "region must be between 0 and 3\n");
            return 2;
        }
        region = parsed;
    }
    int fd = open(argv[1], O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        perror("open");
        return 1;
    }
    if (getrandom(nonce, sizeof(nonce), 0) != sizeof(nonce)) {
        perror("getrandom");
        return 1;
    }
    memcpy(frame + NONCE_OFFSET, nonce, sizeof(nonce));
    frame[511] = 2; /* READ_WRITE_COUNTER, as opposed to an authenticated write */
    if (transfer(fd, 0, region, frame))
        return 1;
    memset(frame, 0, sizeof(frame));
    if (transfer(fd, 1, region, frame))
        return 1;
    unsigned response = (frame[510] << 8) | frame[511];
    unsigned result = (frame[508] << 8) | frame[509];
    printf("RPMB region %u counter response type=0x%04x result=0x%04x nonce_matches=%s\n",
           region, response, result, memcmp(frame + NONCE_OFFSET, nonce, sizeof(nonce)) ? "no" : "yes");
    if (response != 0x0200 || memcmp(frame + NONCE_OFFSET, nonce, sizeof(nonce)))
        return 1;
    if (result == 0x0007) {
        fputs("RPMB authentication key is not programmed for this region.\n", stderr);
        return 3;
    }
    return result != 0;
}
