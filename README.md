# linoxs

Run a real Linux kernel as an ordinary macOS process on Apple Silicon. Linux
programs run natively inside a kernel-less Hypervisor.framework VM; their
syscalls and page faults trap out to a User-mode Linux kernel in macOS
userspace.

Status: **M2 done**: the UML kernel boots as a macOS process to mounting an
ext4 root (`tools/m2/boot-test.sh`); it cannot run user programs until the
HVF backend (M3). M0 and the M1 trap prototype are done too.

- [Design](docs/DESIGN.md): architecture, risks, milestones, verification log
- [Host-function inventory](docs/host-inventory.md): what UML needs from the host, and the macOS equivalent
- [Candidate workloads](docs/workloads.md): what M0 will run on Carrick and Apple `container`
- [Decisions](docs/decisions/)
- [M0 report](docs/m0-report.md): results and recommendation
- [Plan](docs/plan.md): M0 tasks, who does what, status
- [Machine setup](docs/dev-setup.md)
