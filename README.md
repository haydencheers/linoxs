# linoxs

Run a real Linux kernel as an ordinary macOS process on Apple Silicon. Linux
programs run natively inside a kernel-less Hypervisor.framework VM; their
syscalls and page faults trap out to a User-mode Linux kernel in macOS
userspace.

Status: **M0, research only.** Nothing runs yet.

- [Design](docs/DESIGN.md): architecture, risks, milestones, verification log
- [Host-function inventory](docs/host-inventory.md): what UML needs from the host, and the macOS equivalent
- [Candidate workloads](docs/workloads.md): what M0 will run on Carrick and Apple `container`
- [Decisions](docs/decisions/)
- [Plan](docs/plan.md): M0 tasks, who does what, status
- [Machine setup](docs/dev-setup.md)
