// SPDX-License-Identifier: GPL-2.0
/*
 * User-defined networks (plan R.3), in linoxs-net: included by linoxs-net.c.
 *
 *   --network DIR:ADDR   one for each network the guest is on
 *
 * DIR is the network's folder (~/.linoxs/networks/NAME): `subnet` (its
 * a.b.c.0/24) and `members`, lines "ADDR NAME [ALIAS...]", written by
 * linoxs. The guest has ADDR on its eth0 beside 10.0.2.15 (init does it,
 * from LINOXS_NETS).
 *
 * No daemon and no bridge: each linoxs-net binds a datagram socket at
 * DIR/ADDR, and IP packets between members go from one linoxs-net to the
 * other's socket, without their Ethernet header. To the guest the network
 * is a link with every other member on it: linoxs-net answers its ARP
 * questions for them (with the MAC below), while their socket is there.
 *
 * Names: DNS questions to slirp's 10.0.2.3 for a member's name or alias are
 * answered here from `members`, read again for each question, so that a
 * container that joins later is found at once, as with docker's DNS. Other
 * questions go on to slirp.
 */
#include <arpa/inet.h>
#include <ctype.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/un.h>

#define MAX_NETS 8

static const char *xpath(const char *dir, const char *name)
{
	static char p[1024];
	snprintf(p, sizeof(p), "%s/%s", dir, name);
	return p;
}

/* os-linoxs/net.c's, until the guest's own frames say otherwise (--mac-address) */
static uint8_t guest_mac[6] = { 0x52, 0x54, 0x00, 0x12, 0x34, 0x56 };
static const uint8_t peers_mac[6] = { 0x52, 0x54, 0x00, 0x6c, 0x6e, 0x78 };	/* "lnx": every member */

static struct net {
	char dir[512];
	struct in_addr self, base;	/* base: the /24's network address */
	int fd;
	int drop;		/* a throwaway run's: it leaves the members when it ends */
} nets[MAX_NETS];
static int nnets;

static int net_add(const char *spec)
{
	char s[600];
	struct net *n = &nets[nnets];
	struct sockaddr_un a = { .sun_family = AF_UNIX };
	int big = 4 << 20;

	snprintf(s, sizeof(s), "%s", spec);
	size_t sl = strlen(s);
	if (sl > 5 && !strcmp(s + sl - 5, ":drop")) {
		n->drop = 1;
		s[sl - 5] = 0;
	}
	spec = s;
	const char *colon = strrchr(spec, ':');
	if (!colon || nnets == MAX_NETS || (size_t)(colon - spec) >= sizeof(n->dir))
		return -1;
	memcpy(n->dir, spec, (size_t)(colon - spec));
	n->dir[colon - spec] = 0;
	if (inet_pton(AF_INET, colon + 1, &n->self) != 1)
		return -1;
	n->base.s_addr = n->self.s_addr & htonl(0xffffff00);
	if ((size_t)snprintf(a.sun_path, sizeof(a.sun_path), "%s/%s", n->dir, colon + 1) >= sizeof(a.sun_path)) {
		fprintf(stderr, "linoxs-net: %s/%s: the path is too long for a socket\n", n->dir, colon + 1);
		return -1;
	}
	n->fd = socket(AF_UNIX, SOCK_DGRAM, 0);
	if (n->fd < 0)
		return -1;
	unlink(a.sun_path);	/* of a machine that ended without cleaning up */
	if (bind(n->fd, (struct sockaddr *)&a, sizeof(a))) {
		fprintf(stderr, "linoxs-net: %s: %s\n", a.sun_path, strerror(errno));
		return -1;
	}
	fcntl(n->fd, F_SETFL, O_NONBLOCK);
	fcntl(n->fd, F_SETFD, FD_CLOEXEC);
	setsockopt(n->fd, SOL_SOCKET, SO_SNDBUF, &big, sizeof(big));
	setsockopt(n->fd, SOL_SOCKET, SO_RCVBUF, &big, sizeof(big));
	nnets++;
	return 0;
}

static void net_cleanup(void)
{
	for (int i = 0; i < nnets; i++) {
		struct net *n = &nets[i];
		char ip[INET_ADDRSTRLEN];
		inet_ntop(AF_INET, &n->self, ip, sizeof(ip));
		unlink(xpath(n->dir, ip));
		if (!n->drop)
			continue;
		/* Out of the members, under their lock (cli/network.c) */
		char members[1024], tmp[1100], line[1024];
		snprintf(members, sizeof(members), "%s", xpath(n->dir, "members"));
		snprintf(tmp, sizeof(tmp), "%s.drop-%d", members, (int)getpid());
		int l = open(xpath(n->dir, "lock"), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
		if (l < 0 || flock(l, LOCK_EX))
			continue;
		FILE *in = fopen(members, "r"), *out = fopen(tmp, "w");
		size_t il = strlen(ip);
		while (in && out && fgets(line, sizeof(line), in))
			if (strncmp(line, ip, il) || line[il] != ' ')
				fputs(line, out);
		if (in)
			fclose(in);
		if (out && !fclose(out))
			rename(tmp, members);
		close(l);
	}
}

static struct net *net_of(struct in_addr a)
{
	for (int i = 0; i < nnets; i++)
		if ((a.s_addr & htonl(0xffffff00)) == nets[i].base.s_addr)
			return &nets[i];
	return NULL;
}

/* Is a member at A running, so that packets can go to it? */
static int peer_there(struct net *n, struct in_addr a, struct sockaddr_un *to)
{
	struct stat st;
	char ip[INET_ADDRSTRLEN];

	if (a.s_addr == n->self.s_addr || a.s_addr == n->base.s_addr || (ntohl(a.s_addr) & 0xff) == 0xff)
		return 0;
	inet_ntop(AF_INET, &a, ip, sizeof(ip));
	memset(to, 0, sizeof(*to));
	to->sun_family = AF_UNIX;
	snprintf(to->sun_path, sizeof(to->sun_path), "%s/%s", n->dir, ip);
	return !stat(to->sun_path, &st) && S_ISSOCK(st.st_mode);
}

/* ---- ARP ---- */

static int arp_answer(const uint8_t *f, size_t len)
{
	/* Ethernet 14, then ARP for IPv4 over Ethernet: 28 */
	if (len < 42 || f[12] != 0x08 || f[13] != 0x06 || f[20] != 0 || f[21] != 1)
		return 0;
	memcpy(guest_mac, f + 6, 6);	/* who asks is the guest */
	struct in_addr target;
	memcpy(&target, f + 38, 4);
	struct net *n = net_of(target);
	struct sockaddr_un to;
	if (!n)
		return 0;
	if (!peer_there(n, target, &to))
		return 1;	/* no answer: "no route to host" */
	uint8_t r[42];
	memcpy(r, f + 6, 6);			/* to the asker */
	memcpy(r + 6, peers_mac, 6);
	r[12] = 0x08, r[13] = 0x06;
	memcpy(r + 14, f + 14, 6);		/* htype, ptype, hlen, plen */
	r[20] = 0, r[21] = 2;			/* a reply */
	memcpy(r + 22, peers_mac, 6);
	memcpy(r + 28, f + 38, 4);		/* the asked address is ours */
	memcpy(r + 32, f + 22, 10);		/* to their MAC and address */
	send_packet(r, sizeof(r), NULL);
	return 1;
}

/* ---- IP between members ---- */

static int to_peer(const uint8_t *f, size_t len)
{
	if (len < 34 || f[12] != 0x08 || f[13] != 0x00)
		return 0;
	memcpy(guest_mac, f + 6, 6);
	struct in_addr dst;
	memcpy(&dst, f + 30, 4);
	struct net *n = net_of(dst);
	struct sockaddr_un to;
	if (!n)
		return 0;
	if (peer_there(n, dst, &to))
		(void)sendto(n->fd, f + 14, len - 14, MSG_DONTWAIT, (struct sockaddr *)&to, sizeof(to));
	return 1;
}

static void from_peers(struct net *n)
{
	static uint8_t f[FRAME_MAX];

	for (int k = 0; k < 256; k++) {
		ssize_t r = recv(n->fd, f + 14, sizeof(f) - 14, MSG_DONTWAIT);
		if (r < 20)
			return;
		memcpy(f, guest_mac, 6);
		memcpy(f + 6, peers_mac, 6);
		f[12] = 0x08, f[13] = 0x00;
		send_packet(f, (size_t)r + 14, NULL);
	}
}

/* ---- names ---- */

/* The member called NAME (any case) in N's members file */
static int member_named(struct net *n, const char *name, struct in_addr *a)
{
	FILE *f = fopen(xpath(n->dir, "members"), "r");
	char line[1024];
	int found = 0;

	while (f && !found && fgets(line, sizeof(line), f)) {
		char *w = strtok(line, " \t\n"), *addr = w;
		while (w && (w = strtok(NULL, " \t\n")))
			if (!strcasecmp(w, name) && inet_pton(AF_INET, addr, a) == 1)
				found = 1;
	}
	if (f)
		fclose(f);
	return found;
}

static uint16_t ip_sum(const uint8_t *p, size_t n)
{
	uint32_t s = 0;
	for (size_t i = 0; i + 1 < n; i += 2)
		s += (uint32_t)p[i] << 8 | p[i + 1];
	while (s >> 16)
		s = (s & 0xffff) + (s >> 16);
	return (uint16_t)~s;
}

/* A question to 10.0.2.3:53 for a member: answered here */
static int dns_answer(const uint8_t *f, size_t len)
{
	if (!nnets || len < 14 + 20 + 8 + 12 || f[12] != 0x08 || f[13] != 0x00 || f[23] != 17)
		return 0;
	size_t ihl = (size_t)(f[14] & 0x0f) * 4;
	const uint8_t *udp = f + 14 + ihl, *q = udp + 8;
	if (14 + ihl + 8 + 12 > len || f[30] != 10 || f[31] != 0 || f[32] != 2 || f[33] != 3 ||
	    udp[2] != 0 || udp[3] != 53)
		return 0;
	size_t qlen = len - (size_t)(q - f);
	if ((q[2] & 0x80) || q[4] != 0 || q[5] != 1)	/* a question, one of them */
		return 0;
	char name[256];
	size_t at = 12, nn = 0;
	while (at < qlen && q[at]) {
		size_t l = q[at];
		if (l > 63 || at + 1 + l >= qlen || nn + l + 1 >= sizeof(name))
			return 0;
		if (nn)
			name[nn++] = '.';
		memcpy(name + nn, q + at + 1, l);
		nn += l;
		at += 1 + l;
	}
	name[nn] = 0;
	if (at + 5 > qlen)
		return 0;
	size_t qend = at + 5;			/* the 0, type, class */
	uint16_t type = (uint16_t)(q[at + 1] << 8 | q[at + 2]);
	struct in_addr a;
	int found = 0;
	for (int i = 0; i < nnets && !found; i++)
		found = member_named(&nets[i], name, &a);
	if (!found)
		return 0;

	static uint8_t r[FRAME_MAX];
	uint8_t *ri = r + 14, *ru = ri + 20, *rq = ru + 8;
	memcpy(r, f + 6, 6);
	memcpy(r + 6, f, 6);
	r[12] = 0x08, r[13] = 0x00;
	memcpy(rq, q, qend);
	rq[2] = 0x80 | 0x04 | (q[2] & 0x01);	/* a reply, authoritative; RD as asked */
	rq[3] = 0x80;				/* RA; NOERROR */
	rq[6] = 0, rq[7] = type == 1 ? 1 : 0;	/* A: one answer; else none */
	rq[8] = rq[9] = rq[10] = rq[11] = 0;
	size_t n = qend;
	if (type == 1) {
		static const uint8_t ans[] = { 0xc0, 12, 0, 1, 0, 1, 0, 0, 0, 5, 0, 4 };	/* TTL 5 s */
		memcpy(rq + n, ans, sizeof(ans));
		n += sizeof(ans);
		memcpy(rq + n, &a, 4);
		n += 4;
	}
	ru[0] = udp[2], ru[1] = udp[3];		/* from 53 */
	ru[2] = udp[0], ru[3] = udp[1];
	ru[4] = (uint8_t)((8 + n) >> 8), ru[5] = (uint8_t)(8 + n);
	ru[6] = ru[7] = 0;			/* no checksum: allowed for IPv4 */
	memset(ri, 0, 20);
	ri[0] = 0x45;
	ri[2] = (uint8_t)((28 + n) >> 8), ri[3] = (uint8_t)(28 + n);
	ri[8] = 64, ri[9] = 17;
	memcpy(ri + 12, f + 30, 4);		/* from 10.0.2.3 */
	memcpy(ri + 16, f + 26, 4);		/* to the asker */
	uint16_t s = ip_sum(ri, 20);
	ri[10] = (uint8_t)(s >> 8), ri[11] = (uint8_t)s;
	send_packet(r, 14 + 28 + n, NULL);
	return 1;
}

/* A frame from the guest: 1 if it was for a network here */
static int net_frame(const uint8_t *f, size_t len)
{
	return nnets && (arp_answer(f, len) || to_peer(f, len) || dns_answer(f, len));
}
