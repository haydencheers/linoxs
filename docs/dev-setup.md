# Development machine setup

Machine surveyed 18 Dec 2026: Apple M4 Pro (12 cores, 24 GB), macOS 26.7.3
(25G342), SIP enabled, `kern.hv_support = 1`. Xcode installed with the MacOSX27
SDK. Nothing else (no Homebrew, Rust, Go, gh).

Setup is split by milestone so nothing is installed before it is needed.

## Now (blocks everything)

1. **Accept the Xcode licence** (done 18 Dec 2026). Until this is done,
   `git`, `clang` and `python3` all refuse to run.

   ```sh
   sudo xcodebuild -license accept
   ```

2. **Confirm HVF and ad-hoc signing** (the brief asks for this first):

   ```sh
   tools/hvf-check/run.sh
   ```

   Expected: the entitled build prints `PASS`, the build without the
   entitlement fails with `HV_DENIED`. Both done 18 Dec 2026: passed as
   expected.

## M0

| Need | Tool | Why |
|---|---|---|
| Package manager | Homebrew (https://brew.sh) | for everything below |
| Real Linux kernel baseline | Apple `container` (signed `.pkg` from https://github.com/apple/container/releases) | workload baselines; also an arm64 Linux box to build the UML port in |
| Carrick | Rust via rustup (https://rustup.rs), then `just` | build and run the closest competitor |
| GitHub CLI | `brew install gh` | optional, convenience |
| YAML parser | `brew install libyaml` (MIT) | building `linoxs` from 22 Dec 2026: `compose.yaml` (plan R.8); linked statically |

Building the UML port needs arm64 Linux. A Debian container under Apple
`container` is enough: `make ARCH=um SUBARCH=arm64 LLVM=1 defconfig && make
ARCH=um SUBARCH=arm64 LLVM=1 -j12`.

## Later

- M1: nothing beyond Xcode. There is no ELF linker on macOS (no `ld.lld`;
  Apple's `ld` writes only Mach-O), so `tools/minild/minild.py` links the
  test programs. Optional cross-check against real lld:
  `tests/guest/lld-check.sh` (uses Apple `container` and Debian 13).
- M2: `e2fsprogs` (`mkfs.ext4` for root images), an aarch64 cross toolchain or
  the Linux container for building kernel objects.

- G.4 (done 20 Dec 2026): `brew install mesa`, for its Vulkan driver on Metal,
  KosmicKrisp. Mesa 26.3.2 and 18 dependencies, about 1.8 GB, of which LLVM is
  1.6. linoxs-gpu loads the driver when it runs; building needs nothing of it.

## The kernel source's disk

The kernel source and the test roots are on a disk image of their own,
`build/linoxs-cs.sparsebundle`, at `/Volumes/linoxs-cs`: Linux's source has
files whose names differ only in upper and lower case, which the Mac's disk
does not keep apart. The scripts that need it connect it themselves
(`tools/source-disk.sh`), without an icon on the Desktop. Running linoxs does
not need it.
