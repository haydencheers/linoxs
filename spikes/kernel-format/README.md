# Spike 2.1: kernel binary format

Disposable. Answers DESIGN.md risk 2; the result is decision 0003.

- `run.sh`: builds `guest.c` as a freestanding static-pie ELF in Debian 13 and
  runs it from `loader.c`, a Mach-O host. Exit 0 = all checks pass.
- `probe-macho/constructs.c`: kernel constructs the Mach-O toolchain rejects
  (`clang --target=arm64-apple-macos -c constructs.c`).
