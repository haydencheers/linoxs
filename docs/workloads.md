# M0 candidate workloads

Purpose: find at least one worthwhile workload that Carrick fails *because it
has no real kernel* (M0 exit test). Each workload also gives a baseline on
Apple `container` (a real Linux kernel in a lightweight VM) for later
performance comparison.

Status: first full pass done 18 Dec 2026 (results below). Baselines 09 and
10, the 5-run medians and the syscall-rate (strace) runs are still to do.

## Results, 18 Dec 2026

Single runs (REPS=1), Apple M4 Pro, 12 cores, 24 GB, macOS 26.7.3 (25G342).
All three runtimes used the same Debian 12 package set; Apple container and
Carrick ran the identical image `linoxs-m0:1` (`bench/m0/image/build.sh`).

- Apple container 1.8.0: `results/m0/20261218-171647-container`
- Carrick `1e600813` (HEAD, 18 Dec): `results/m0/20261218-171709-carrick`
- UML kernel (`tools/uml-build`, pinned `32e5e10b` + `linoxs.config`, 16K
  pages, seccomp userspace mode, booted inside Apple container):
  `build/uml/probes-boot.log` (not committed)

| # | Workload | Apple container | UML | Carrick | Counts for M0? |
|---|---|---|---|---|---|
| 0 | getppid cost | 71.8 ns median of batches | (not run) | 7,416 ns | baseline |
| 1 | strace / gdb | PASS | PASS | FAIL: `strace` could not be exec'd (ENOMEM, see below) | not yet |
| 2 | fork with threads, Redis BGSAVE | PASS | PASS | FAIL: `grep`/`sleep` could not be exec'd | not yet |
| 3 | dockerd + hello-world | PASS | PASS | FAIL: exec ENOMEM before dockerd answered | not yet |
| 4 | iptables filters traffic | PASS | PASS | FAIL: no output (crash or hang) | not yet |
| 5 | bpftrace tracepoint | PASS | **FAIL**: UML has no `HAVE_PERF_EVENTS` | FAIL: could not attach | **no**: linoxs fails too |
| 6 | bwrap namespaces + seccomp | PASS | PASS | FAIL: cannot create a veth | probably |
| 7 | cgroup v2 memory limit | PASS | PASS | FAIL: "memory controller not available" | **yes** |
| 8 | Go HTTP load, 50k requests | PASS | (not run) | FAIL: no output | baseline |

### Carrick failures that are not about missing kernel features

Found while getting the workloads to reach their feature; each reproduced on
plain `debian:12` (and the first on `alpine:3`) with Carrick `1e600813`:

- **A container can exec only 98 processes.** The 99th and every later
  `execve` fails with ENOMEM (`/bin/true` loop). This is what failed 01–03,
  so they say nothing yet about ptrace, fork-with-threads or Docker.
- **`apt-get update` fails**: apt grows its cache with `mremap`, which fails
  ("Dynamic MMap ran out of room"). Worked around by presizing
  `APT::Cache-Start` (`bench/m0/lib.sh`).
- **The Go toolchain fails**: the linker reports "mapping output file failed:
  function not implemented", and `fork/exec` of the compiler returns ENOMEM.
  Worked around by prebuilding Go binaries into the image.
- **`apt-get install` livelocks** (200% CPU for 10+ minutes). Worked around
  by preinstalling packages into the image.
- `/proc/self/status` returns ENOSYS.

A week-old Carrick (`2b5eb1ef`, 11 Dec) aborts on every run on this Mac
("native physical grant admission mismatch"), so the exec limit could not be
checked against an earlier build. Carrick's docs refer to macOS 27; this Mac
runs 26.7.3, which may explain both [I].

## Selection

Two kinds of workload:

- **Probes** (P): chosen because Carrick's own docs say the feature is
  missing or partial. If Carrick passes, the gap has closed and the probe is
  struck off.
- **Baselines** (B): ordinary workloads both systems should run. They give
  syscall rates and timings for the M1 slowdown estimate.

Carrick references are to its docs at HEAD on 18 Dec 2026
(`docs/syscalls-emulation-map.md` unless noted).

Scripts: `bench/m0/workloads/NN-*.sh`, run with `bench/m0/run.sh
<container|carrick>`. A verdict is a marker line, never an exit status.

| # | Workload | Kind | Why | Carrick expectation |
|---|---|---|---|---|
| 0 | `getppid` via raw `svc`, 1M calls | B | Native syscall cost on a real kernel: the M1 trap round trip is compared with this | should pass |
| 1 | `strace -f` of a small program; `gdb` breakpoint + step | P | Debugging Linux binaries is a normal developer need | `ptrace(2)` op surface "otherwise `ENOSYS`" → fail |
| 2 | Redis `BGSAVE` (fork of a multithreaded process, no exec) | P | Common real-world pattern; also Python `multiprocessing` with threads | "post-fork-without-exec pthread `EAGAIN` safety guard" (`docs/native-default-conformance-campaign.md`) → likely fail |
| 3 | `dockerd` + `docker run hello-world` inside the guest (overlay2, cgroup v2, netns, iptables) | P | Docker-in-Docker / CI runners; the UML port already does this | `unshare` degraded, `setns` deferred, no netfilter → fail |
| 4 | `iptables`/`nft` rules + a test that traffic is filtered | P | Firewall and CNI development | no packet-filter API → fail |
| 5 | `bpftrace -e 'tracepoint:syscalls:sys_enter_openat { @[comm] = count(); }'`, or a libbpf socket filter that must actually drop packets | P | eBPF development | programs "never executed" → fail |
| 6 | `bwrap` (bubblewrap) sandbox, or headless Chromium with its sandbox on | P | User namespaces + seccomp-bpf sandboxes are used by Flatpak, browsers, CI tools | `seccomp` "no-op-accept", namespaces partial → fail or silently unsandboxed |
| 7 | cgroup v2 memory limit: a process touching 256 MB in a 64 MB cgroup is OOM-killed | P | The kernel feature systemd, Docker and Kubernetes rely on. Replaces "systemd as PID 1", which would mostly test how each runtime starts an init | cgroups not real → fail |
| 8 | Static Go HTTP server with an in-guest load generator, 50 clients, 50k requests | B | Network + scheduler heavy; close to the Goal 1 exit test (M4). Port publishing to the Mac is tested later | should pass |
| 9 | `go build -a` of `github.com/spf13/cobra` v1.8.1 with an empty cache | B | Syscall- and file-heavy developer loop; worst case for trap cost. (`npm ci` dropped: its timing is mostly network) | should pass |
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
