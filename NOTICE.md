# Notices

linoxs is under GPL-2.0 ([LICENSE](LICENSE)), except where a file says
otherwise. These parts come from other projects:

| Part | From | Licence |
|---|---|---|
| The kernel: `kernel/patches/`, `kernel/overlay/`, and the kernel built from them | Linux, through [zalexdev/linux-um-arm64](https://github.com/zalexdev/linux-um-arm64) at `32e5e10b` | GPL-2.0, as the kernel's `COPYING` says |
| `host/main.c`, `host/os-darwin/file.c`, `irq.c`, `mem.c`, `process.c`, `signal.c`, `smp.c`, `time.c`, `hostfs.c` | Ports of User-mode Linux's `arch/um/os-Linux/` and `fs/hostfs/hostfs_user.c` (Jeff Dike, Anton Ivanov, Thomas Meyer, PathScale, Cisco Systems and others) | GPL-2.0; the copyright lines are kept in each file |
| `gpu/virglrenderer/` | [virglrenderer](https://gitlab.freedesktop.org/virgl/virglrenderer) 1.1.0, the parts that its Vulkan renderer (Venus) needs, with Mesa's utility code | MIT (`gpu/virglrenderer/COPYING` and each file) |
| `gpu/virtio_gpu.h` | Linux's `include/uapi/linux/virtio_gpu.h` (Red Hat) | BSD-3-Clause, as the file says |
| `gpu/virglrenderer/include/vk_video/`, `venus-protocol/vulkan_core.h` | Khronos Group | Apache-2.0 or MIT, as each file says |
| `tools/guest/qemu-*.patch`, and the QEMU built with them into `build/guest/initramfs-amd64.cpio` | Changes to [QEMU](https://www.qemu.org) 10.0, built from Debian 13's source package with Debian's patches (`tools/guest/qemu.sh`) | GPL-2.0, as QEMU's `COPYING` says |
| `tools/guest/xwayland-satellite.patch` | Changes to [xwayland-satellite](https://github.com/Supreeeme/xwayland-satellite) | MPL-2.0, as xwayland-satellite |

Used, not included: libslirp (BSD-3-Clause, linked by `linoxs-net`, a program
of its own), libyaml (MIT, linked into `linoxs`, whose binary must then carry
its licence text), Mesa (MIT, loaded by `linoxs-gpu` when it runs), and the Linux
programs and libraries that the build scripts install into Debian and Fedora
containers. Container images that linoxs fetches are under their own licences;
among them `moby/buildkit` (Apache-2.0), which `linoxs build` fetches from
Docker Hub and runs in a container of its own: linoxs neither includes nor
links it (decision 0026).

Anyone who distributes built programs, rather than this source, should check
what that takes for each part above, in particular the kernel's GPL-2.0.
