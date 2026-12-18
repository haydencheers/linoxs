# Plan

Last updated 18 Dec 2026. The design and milestone exit tests are in
`DESIGN.md`; this file is the working order of tasks and who does what.

Rule from the brief: no milestone starts until the previous one's exit test
passes. So only M0 is planned in detail; later milestones are a sketch.

## M0: validate the premise

Exit test: at least one worthwhile workload that Carrick fails because it has
no real kernel. Otherwise stop and reconsider.

| # | Task | Who | Needs | Status |
|---|---|---|---|---|
| 0.1 | Survey machine, accept Xcode licence | owner | | done |
| 0.2 | Confirm HVF works with ad-hoc signing (`tools/hvf-check`) | Claude | 0.1 | done: passes |
| 0.3 | Verify the brief's claims against source and headers | Claude | | done, see DESIGN.md log |
| 0.4 | UML host-function inventory | Claude | | done, `host-inventory.md` |
| 0.5 | Propose candidate workloads | Claude | | done, `workloads.md` |
| 0.6 | Write workload harness (`bench/m0`) | Claude | | done; untested until 0.7 |
| 0.7 | Install Homebrew, Apple `container`, rustup | owner | | done (Homebrew still installing) |
| 0.8 | Confirm or edit the workload list | owner | 0.5 | accepted as run |
| 0.9 | Run harness on Apple `container` (real-kernel reference); fix the harness where it is wrong | Claude | 0.7 | done: all pass; 5-run medians and syscall counts in `m0-report.md` |
| 0.10 | Build Carrick at a pinned commit (`just build`), run harness on it | Claude | 0.7 | done at `1e600813`; blocked by a 98-exec limit, see `workloads.md` |
| 0.11 | Build the arm64 UML port in a Debian container and boot Alpine (`tools/uml-build`) | Claude | 0.7 | done: boots, 16K pages |
| 0.12 | Run the probe workloads on that UML build, to show the kernel we would ship can pass them | Claude | 0.11 | done: 6/7 pass, eBPF fails (no perf events on UML) |
| 0.13 | M0 report: results table, syscall rates, slowdown inputs for M1, go / stop recommendation | Claude | 0.9–0.12 | done: `docs/m0-report.md` |
| 0.14 | Go / stop decision; answer DESIGN.md open questions | owner | 0.13 | exit test met (owner, 18 Dec 2026: workload 07 counts); open questions still open |

0.12 is an addition to the brief's M0. A probe only counts if Carrick fails it
*and* the UML kernel passes it; otherwise linoxs would fail it too.

## M1: HVF trap prototype

Done 18 Dec 2026, run in parallel with M0 at the owner's request; merged into
`main`. Exit test passed (`spikes/hvf-trap/test.sh`, 25 tests). Trap round
trip 739 ns vs 79.5 ns native (`docs/m0-report.md`).

## M2: kernel boots on macOS

Exit test: the UML kernel, running as a macOS process, boots to mounting an
ext4 root and panics only because init cannot run. No user programs, no HVF.

| # | Task | Who | Needs | Status |
|---|---|---|---|---|
| 2.1 | Risk-2 spike: (a) Mach-O host loading an ELF kernel through a host-call table, vs (b) linking the kernel as Mach-O. Decision record 0003 | Claude | | done: (a), `docs/decisions/0003-elf-kernel-in-macho-host.md` |
| 2.2 | Kernel side: replace `arch/um/os-Linux` with a layer that calls the host through the chosen interface; patch series under `kernel/` | Claude | 2.1 | |
| 2.3 | macOS host layer (`host/`): memory (RAM file, aliasing at 16K), threads and `setjmp`/`longjmp`, console on fds, block I/O for ubd | Claude | 2.1 | |
| 2.4 | IRQ redesign: timer and I/O interrupts without `timer_create`, `F_SETSIG`, `signalfd` (kqueue thread + `EVFILT_USER`, see `host-inventory.md`) | Claude | 2.1 | |
| 2.5 | Boot to "VFS: Mounted root", panic on init; script it as the M2 exit test | Claude | 2.2–2.4 | |

2.3 and 2.4 can be written and unit-tested on macOS without the kernel, so
they can run in parallel once 2.1 fixes the interface.

## Later (sketch only, not scaffolded)

- **M3–M7**: as in DESIGN.md.
