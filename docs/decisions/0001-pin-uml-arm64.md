# 0001: Pin the arm64 UML port

Date: 2026-12-18. Status: accepted.

Kernel source is zalexdev/linux-um-arm64, branch `um-arm64`, pinned at
`32e5e10b81d8882bdaf77b71e4106a941840c750` (17 Oct 2026, Linux 7.2-rc4 base,
38 commits on top).

Why: the port is unmerged (risk 7). Pinning makes every inventory line and
every later patch refer to one tree. Our changes will live as a patch series
under `kernel/` (from M2), never as edits to a fork we cannot rebase.

Revisit when: upstream merges the port, or we need a fix from a later commit.
