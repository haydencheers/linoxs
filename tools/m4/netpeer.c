// SPDX-License-Identifier: GPL-2.0
/*
 * netpeer: a stand-in for linoxs-net that checks the Ethernet datapath
 * (kernel os-linoxs/net.c <-> socketpair <-> host) without a NAT. It
 * answers ARP for 10.0.2.2 and ICMP echo sent to it, and counts frames.
 *
 *   LINOXS_NET_HELPER=build/m4/netpeer linoxs run busybox ping 10.0.2.2
 */
#include <arpa/inet.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/event.h>
#include <sys/socket.h>
#include <unistd.h>

static const uint8_t gw_mac[6] = { 0x52, 0x55, 0x0a, 0x00, 0x02, 0x02 };
static const uint8_t gw_ip[4] = { 10, 0, 2, 2 };

static uint16_t csum(const void *p, size_t n)
{
	const uint8_t *b = p;
	uint32_t s = 0;

	for (size_t i = 0; i + 1 < n; i += 2)
		s += (uint32_t)b[i] << 8 | b[i + 1];
	if (n & 1)
		s += (uint32_t)b[n - 1] << 8;
	while (s >> 16)
		s = (s & 0xffff) + (s >> 16);
	return (uint16_t)~s;
}

int main(int argc, char **argv)
{
	int fd = -1, parent = -1;
	unsigned long frames = 0, replies = 0;

	for (int i = 1; i + 1 < argc; i++) {
		if (!strcmp(argv[i], "--fd"))
			fd = atoi(argv[++i]);
		else if (!strcmp(argv[i], "--parent"))
			parent = atoi(argv[++i]);
		else if (!strcmp(argv[i], "--ready")) {	/* as linoxs-net: we are up */
			int r = atoi(argv[++i]);
			(void)!write(r, "1", 1);
			close(r);
		}
	}
	if (fd < 0)
		return 2;
	int kq = kqueue();
	struct kevent ev[2];
	EV_SET(&ev[0], fd, EVFILT_READ, EV_ADD, 0, 0, NULL);
	EV_SET(&ev[1], parent, EVFILT_PROC, EV_ADD, NOTE_EXIT, 0, NULL);
	kevent(kq, ev, parent > 0 ? 2 : 1, NULL, 0, NULL);
	for (;;) {
		struct kevent got;
		if (kevent(kq, NULL, 0, &got, 1, NULL) < 1)
			continue;
		if (got.filter == EVFILT_PROC)
			break;
		uint8_t f[2048];
		ssize_t n = recv(fd, f, sizeof(f), 0);
		if (n <= 0)
			break;
		frames++;
		uint16_t type = (uint16_t)(f[12] << 8 | f[13]);
		if (type == 0x0806 && n >= 42 && f[21] == 1 && !memcmp(f + 38, gw_ip, 4)) {
			/* ARP request for the gateway: reply */
			uint8_t r[42];
			memcpy(r, f + 6, 6);
			memcpy(r + 6, gw_mac, 6);
			memcpy(r + 12, f + 12, 8);
			r[20] = 0;
			r[21] = 2;
			memcpy(r + 22, gw_mac, 6);
			memcpy(r + 28, gw_ip, 4);
			memcpy(r + 32, f + 22, 10);
			send(fd, r, sizeof(r), 0);
			replies++;
		} else if (type == 0x0800 && n >= 42 && f[23] == 1 &&
			   !memcmp(f + 30, gw_ip, 4) && f[34] == 8) {
			/* ICMP echo request to the gateway: reply */
			size_t ihl = (f[14] & 0xf) * 4;
			uint8_t r[2048];
			memcpy(r, f, (size_t)n);
			memcpy(r, f + 6, 6);
			memcpy(r + 6, gw_mac, 6);
			memcpy(r + 26, f + 30, 4);
			memcpy(r + 30, f + 26, 4);
			r[24] = r[25] = 0;
			uint16_t c = csum(r + 14, ihl);
			r[24] = c >> 8; r[25] = c & 0xff;
			uint8_t *icmp = r + 14 + ihl;
			size_t ilen = (size_t)n - 14 - ihl;
			icmp[0] = 0;
			icmp[2] = icmp[3] = 0;
			c = csum(icmp, ilen);
			icmp[2] = c >> 8; icmp[3] = c & 0xff;
			send(fd, r, (size_t)n, 0);
			replies++;
		}
	}
	fprintf(stderr, "netpeer: %lu frames in, %lu replies\n", frames, replies);
	return 0;
}
