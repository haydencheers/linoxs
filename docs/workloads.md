# M0 candidate workloads

Purpose: find at least one worthwhile workload that Carrick fails *because it
has no real kernel* (M0 exit test). Each workload also gives a baseline on
Apple `container` (a real Linux kernel in a lightweight VM) for later
performance comparison.

Status: proposed, not yet run. Nothing here is a measurement.

## Selection

Two kinds of workload:

- **Probes** (P): chosen because Carrick's own docs say the feature is
  missing or partial. If Carrick passes, the gap has closed and the probe is
  struck off.
- **Baselines** (B): ordinary workloads both systems should run. They give
  syscall rates and timings for the M1 slowdown estimate.

Carrick references are to its docs at HEAD on 18 Dec 2026
(`docs/syscalls-emulation-map.md` unless noted).

| # | Workload | Kind | Why | Carrick expectation |
|---|---|---|---|---|
| 1 | `strace -f` of a small program; `gdb` breakpoint + step | P | Debugging Linux binaries is a normal developer need | `ptrace(2)` op surface "otherwise `ENOSYS`" → fail |
| 2 | Redis `BGSAVE` (fork of a multithreaded process, no exec) | P | Common real-world pattern; also Python `multiprocessing` with threads | "post-fork-without-exec pthread `EAGAIN` safety guard" (`docs/native-default-conformance-campaign.md`) → likely fail |
| 3 | `dockerd` + `docker run hello-world` inside the guest (overlay2, cgroup v2, netns, iptables) | P | Docker-in-Docker / CI runners; the UML port already does this | `unshare` degraded, `setns` deferred, no netfilter → fail |
| 4 | `iptables`/`nft` rules + a test that traffic is filtered | P | Firewall and CNI development | no packet-filter API → fail |
| 5 | `bpftrace -e 'tracepoint:syscalls:sys_enter_openat { @[comm] = count(); }'`, or a libbpf socket filter that must actually drop packets | P | eBPF development | programs "never executed" → fail |
| 6 | `bwrap` (bubblewrap) sandbox, or headless Chromium with its sandbox on | P | User namespaces + seccomp-bpf sandboxes are used by Flatpak, browsers, CI tools | `seccomp` "no-op-accept", namespaces partial → fail or silently unsandboxed |
| 7 | `systemd` as PID 1 in a Debian image, start one service | P | Testing services and unit files | cgroups/namespaces → likely fail |
| 8 | Static Go HTTP server; `wrk` from the Mac at 100 connections | B | Goal 1 exit test (M4); network + scheduler heavy | should pass |
| 9 | `go build` of a mid-size module (e.g. `github.com/spf13/cobra`), and `npm ci` of a small app | B | Syscall- and file-heavy developer loop; worst case for trap cost | should pass |
| 10 | `postgres` + `pgbench -T 30` | B | M6 exit image; shared memory, fork-per-connection | should pass |

## What to record per workload

For each of Carrick and Apple `container`:

- pass / fail, and the first error if it fails
- wall time (median of 5)
- for baselines, syscall rate: `strace -c -f` inside Apple `container`
  (real kernel), giving calls per second. This feeds the M1 decision point:
  slowdown ≈ calls/s × (trap round trip − native syscall cost).

Record hardware (this machine: Apple M4 Pro, 12 cores, 24 GB), macOS version
(26.7.3, build 25G342) and tool versions with every result.

## Owner input needed

- Which of these matter to you? Drop or add before we run them. The M0 exit
  test only needs one P workload that is both worthwhile *to you* and fails on
  Carrick for a kernel-shaped reason.
- Anything you actually want to run that is not here?
