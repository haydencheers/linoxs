# 0020: User-defined networks

Status: built, 22 Dec 2026 (plan R.3).

## What

As docker's: `linoxs network create NAME`, then `--network NAME` (and
`--network-alias`) for containers and environments, which then reach each
other by name, and `network ls`, `inspect`, `connect`, `disconnect`, `rm`,
`prune`. Each container stays a machine of its own with its own NAT
(10.0.2.15, decision 0006); a network adds an address beside it.

## How

- `~/.linoxs/networks/NAME/`: `id`, `subnet` (the first free 10.89.X.0/24,
  or `--subnet`, a /24), `members` (lines "ADDR NAME ALIAS..."), `lock`
  (`cli/network.c`). A container or environment has its address from when it
  joins (`create`, `run`, `network connect`) until it leaves (`rm`,
  `network disconnect`); `rename` renames it. So it is the same at each
  start. A throwaway `run --network` joins as `run-PID-TIME` and its
  `linoxs-net` takes it out when it ends.
- The guest: init puts each address on `eth0:1`, `eth0:2`... (from
  `LINOXS_NETS`), so the kernel sees the /24 as a link.
- No daemon and no bridge: each member's `linoxs-net` binds a datagram socket
  at `networks/NAME/ADDR` while its machine runs (`net/networks.c`). It
  answers the guest's ARP questions for another member's address while that
  member's socket is there, and sends the IP packets to it without their
  Ethernet header; the other one puts a header on them for its guest. A
  stopped member gets no ARP answer: "host unreachable" after the kernel's
  3 s, as on a real link.
- Names: DNS questions to slirp's 10.0.2.3 for a member's name or alias are
  answered by `linoxs-net` from `members`, read again for each question (TTL
  5 s), so a container that joins later is found at once, as with docker's
  own DNS server; other questions go on to slirp. AAAA for a member: no
  answer, so programs use the IPv4 address.
- Measured: 1900 MiB from one container to another, busybox `nc`, 6.0
  Gbit/s (M4 Pro, macOS 26.7.3; `tools/net/network-test.py`, 25 checks).

## Limits

- IPv4 and /24 only; no broadcast or multicast between members (mDNS and the
  like do not cross).
- `network connect` and `disconnect` on a running container count from its
  next start (docker's happen at once).
- `--dns` replaces 10.0.2.3, and with it the names of the network.
- No `--internal`, other drivers, or `host` networking: each container is a
  machine of its own. `--ip` (22 Dec 2026) picks a member's address;
  `--link NAME:ALIAS` puts NAME's address on a shared network into
  `/etc/hosts`. `linoxs-net` learns its guest's MAC from what it sends, for
  `--mac-address` (`tools/m6/options-test.sh`).
- Compose files still need Docker inside an environment, or R.8.
