/*
 * nvitem — read and write a single NV item through DIAG.
 *
 *   nvitem get <id>              print the item as hex
 *   nvitem set <id> <hexbytes>   write the item (128-byte item, zero padded)
 *
 * Uses the same DIAG NV frames as imei-tool (0x26 read / 0x27 write), which are
 * known to work against the MF32 modem.  Intended for band-mask experiments
 * (NV 6828) where we need to see the live value before and after a write.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/select.h>

#define DIAG_NV_READ_F		0x26
#define DIAG_NV_WRITE_F		0x27
#define NV_ITEM_DATA_SIZE	128
#define NV_ITEM_PKT_SIZE	(3 + NV_ITEM_DATA_SIZE)

static const char *g_dev = "/dev/rpmsg0"; /* diag-bind */

static int hex2bin(const char *hex, uint8_t *out, size_t max)
{
	size_t n = 0;

	while (hex[0] && hex[1]) {
		unsigned int v;
		if (sscanf(hex, "%2x", &v) != 1 || n >= max)
			return -1;
		out[n++] = (uint8_t)v;
		hex += 2;
	}
	return (int)n;
}

static int nv_transact(uint8_t cmd, uint16_t item, const uint8_t *in,
		       uint8_t *out)
{
	uint8_t buf[NV_ITEM_PKT_SIZE];
	uint8_t resp[NV_ITEM_PKT_SIZE + 16];
	fd_set rfds;
	struct timeval tv;
	ssize_t n = -1;
	int fd, i;

	fd = open(g_dev, O_RDWR | O_NOCTTY);
	if (fd < 0) {
		fprintf(stderr, "open(%s): %s\n", g_dev, strerror(errno));
		return -1;
	}

	memset(buf, 0, sizeof(buf));
	buf[0] = cmd;
	buf[1] = item & 0xFF;
	buf[2] = (item >> 8) & 0xFF;
	if (in)
		memcpy(&buf[3], in, NV_ITEM_DATA_SIZE);

	if (write(fd, buf, sizeof(buf)) != (ssize_t)sizeof(buf)) {
		fprintf(stderr, "write: %s\n", strerror(errno));
		close(fd);
		return -1;
	}

	memset(resp, 0, sizeof(resp));
	for (i = 0; i < 20; i++) {
		FD_ZERO(&rfds);
		FD_SET(fd, &rfds);
		tv.tv_sec = 1;
		tv.tv_usec = 0;
		if (select(fd + 1, &rfds, NULL, NULL, &tv) < 0) {
			if (errno == EINTR)
				continue;
			fprintf(stderr, "select: %s\n", strerror(errno));
			close(fd);
			return -1;
		}
		if (FD_ISSET(fd, &rfds)) {
			n = read(fd, resp, sizeof(resp));
			if (n > 0)
				break;
			if (n < 0 && errno != EINTR) {
				fprintf(stderr, "read: %s\n", strerror(errno));
				close(fd);
				return -1;
			}
		}
	}
	close(fd);

	if (n < (ssize_t)NV_ITEM_PKT_SIZE) {
		fprintf(stderr, "no 0x%02x reply (n=%zd)\n", cmd, n);
		return -1;
	}
	/* This firmware echoes the command byte instead of cmd ^ 1. */
	if (resp[0] != cmd && resp[0] != (uint8_t)(cmd ^ 1)) {
		fprintf(stderr, "bad reply cmd 0x%02x\n", resp[0]);
		return -1;
	}
	if (out)
		memcpy(out, &resp[3], NV_ITEM_DATA_SIZE);

	/* status is little endian right after the payload */
	{
		uint16_t st = (uint16_t)(resp[3 + NV_ITEM_DATA_SIZE] |
					 (resp[4 + NV_ITEM_DATA_SIZE] << 8));
		if (st)
			fprintf(stderr, "status=0x%04x\n", st);
		return st ? -1 : 0;
	}
}

int main(int argc, char **argv)
{
	uint8_t data[NV_ITEM_DATA_SIZE];
	uint16_t item;
	int i;

	if (argc < 3) {
		fprintf(stderr,
			"usage: nvitem get <id>\n"
			"       nvitem set <id> <hexbytes>\n");
		return 2;
	}
	item = (uint16_t)strtoul(argv[2], NULL, 0);

	if (strcmp(argv[1], "get") == 0) {
		if (nv_transact(DIAG_NV_READ_F, item, NULL, data) != 0)
			return 1;
		printf("NV %u:", item);
		for (i = 0; i < NV_ITEM_DATA_SIZE; i++) {
			if (i && i % 16 == 0)
				printf("\n      ");
			printf(" %02x", data[i]);
		}
		printf("\n");
		return 0;
	}

	if (strcmp(argv[1], "set") == 0) {
		int n;
		if (argc < 4) {
			fprintf(stderr, "set needs hex bytes\n");
			return 2;
		}
		memset(data, 0, sizeof(data));
		n = hex2bin(argv[3], data, sizeof(data));
		if (n < 0) {
			fprintf(stderr, "bad hex\n");
			return 2;
		}
		if (nv_transact(DIAG_NV_WRITE_F, item, data, NULL) != 0)
			return 1;
		printf("NV %u written (%d bytes)\n", item, n);
		return 0;
	}

	fprintf(stderr, "unknown command %s\n", argv[1]);
	return 2;
}
