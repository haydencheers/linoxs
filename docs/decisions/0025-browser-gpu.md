# 0025: Browsers on the GPU (plan R.12)

Status: **built, 23 Dec 2026, by option 2, virtio-gpu.** How it works:
[gpu.md](../gpu.md). The first design, a vgem render node with a Vulkan layer,
was approved on 22 Dec 2026 and parked the day after, as it cannot work with the
Mesa that distributions ship (*Why it stopped*). Its trial pieces are kept:
`tools/uml-build/linoxs-drm.config` and `docs/decisions/0025-vgem-platform.patch`;
neither is used.

## Result

Chromium 156 in Debian 13, with Debian's own Mesa and no flags by the user:
compositing, rasterization and WebGL "Hardware accelerated", WebGL not read back,
in `linoxs gui`. VSCodium (Electron) too. Both start without a GPU as well.
`tools/gpu/browser-test.sh` checks Chromium; figures are in
[performance.md](../performance.md#chromium): a WebGL scene at 60 frames a second
in place of 28, scrolling at the same rate for half the CPU time.

What it needed beyond the feasibility below:

- Chromium takes `--use-angle=vulkan`, and Mesa's GBM on Zink. The relay gives it
  both, and only to programs with Chromium's files.
- `linux-dmabuf` version 4, whose feedback names the render node.
- No explicit fences: Chromium and Mesa wait for the GPU themselves.

**What it costs:** a small Vulkan program starts in about 33 ms in place of 27, and
in about 92 if it follows straight on another. A waiting renderer holds 5 MB.

**Firefox too, later the same day.** This decision held that Firefox must wait for
transform feedback in KosmicKrisp. It need not: its page drawing works without, if
Zink says that it has OpenGL 3.3. What stood in the way was a fault in how Mesa
uploads integer textures (`docs/upstream-bugs.md`), which linoxs-gpu now works
around. The price: WebGL 2 pages that use transform feedback do not work on the GPU.
Tried with Firefox 153.9 ESR in Debian 13 only.

**Desktops too, the same day.** Xfce, Plasma and GNOME draw on the GPU, and browsers
in them; Chromium needs no flags there. Two faults of ours showed only with ordinary
programs in them: rows of another length than Mesa's, and windows with 10 bits a
colour.

**What it does not cover:** transform feedback; pictures that are not linear.

## virtio-gpu: feasibility (23 Dec 2026): go

Each doubt about option 2, checked in the source and then by a run. Apple M4
Pro, macOS 26.7.3, Debian 13 with its own Mesa 25.0.7 (unchanged),
KosmicKrisp from Homebrew.

| Doubt | Answer | How we know |
|---|---|---|
| Does UML's virtio transport work on macOS? | Yes. `virtio_uml.c` speaks vhost-user over a socket; with notifications in the socket ("in-band") it needs no eventfd, the one part macOS lacks. The kernel starts the Mac's side itself. | `/dev/dri/renderD128` appears when a parameter of the driver is written, and vulkaninfo names "Virtio-GPU Venus (Apple M4 Pro)" |
| Can programs map the GPU's memory? | Yes, through *the window*: the file that is the machine's memory gets a tail that belongs to no RAM, mapped once in the VM and in the kernel. GPU memory for Linux is made there, so nothing is ever mapped into the VM later. | `tools/gpu/draw.c`: four scenes, read back by the program, as the CPU draws them (`gpu-test.sh`) |
| Can GPU memory go to other programs and the Mac's windows? | Yes: a piece of the window as a dma-buf. Its place in the file is all that linoxs-window needs. | `vkcube --wsi wayland`, 300 frames in a window, no copy |
| Can virglrenderer's Venus run behind it on macOS? | Yes: contexts, blobs, and fences on each timeline, one sandboxed process for each program. Importing a dma-buf needed one hook of ours. | the same runs; fences end `vkDeviceWaitIdle` and vkcube's presents |

What it does not change: the kernel is still a process on macOS, and only
programs are in the VM. UML's own code changes in one place, `physmem.c` (the
window); the rest is a feature bit in the virtio-gpu driver and a writable
parameter in `virtio_uml.c`. How it works: `docs/gpu.md`.

## The problem

Chromium and Firefox run in `linoxs gui` and desktops, but they put pages
together with the CPU (decision 0014). On Wayland, Chromium composites on the
GPU only with buffers it allocates itself, through GBM, on a DRM render node
that the compositor names. We have no `/dev/dri` at all. Firefox needs that
too, and also OpenGL above 2.1 for WebRender, which Zink cannot give over
KosmicKrisp (no transform feedback): Firefox waits for KosmicKrisp either
way. This decision is about Chromium, and the browsers built on it.

## What was found (22 Dec 2026, Apple M4 Pro, macOS 26.7.3)

A trial kernel (`tools/uml-build/linoxs-drm.config`, `VARIANT=-drm`):

- UML can have DRM: with two options UML already has (`UML_DMA_EMULATION`,
  `UML_IOMEM_EMULATION`), `DRM` and `DRM_VGEM` (Linux's "virtual GEM", a DRM
  device without hardware) build and work: `/dev/dri/card0` and
  `renderD128` appear. No new kernel code.
- Cost: the kernel file grows by 6.7 MB (139 to 146 MB, with debug
  information); `run --rm alpine true` took 0.28 s without and 0.25 s with it
  (medians of five), so no measurable difference.
- Chromium 156 (Debian 13) with ANGLE on Vulkan finds the Mac's GPU through
  Venus, and draws WebGL there, but reads it back to the CPU
  (`webgl: enabled_readback`), and composites with the CPU
  (`gpu_compositing: disabled_software`). Its log says why: "Failed to find
  drm render node path". It learns the node from the compositor's
  `linux-dmabuf` feedback (its "main device"), which ours does not send.
- Venus over our socket already offers what the buffers need:
  `VK_EXT_external_memory_dma_buf`, `VK_EXT_image_drm_format_modifier` (we
  play the relay's memory files as dma-bufs, linear only; decision 0014).
- Mesa's GBM on vgem cannot allocate: it falls back to "dumb" buffers, which a
  render node refuses (and which would be CPU memory). Zink could allocate
  through Vulkan instead, but takes a DRM device only if a Vulkan device
  reports the same device numbers (`VK_EXT_physical_device_drm`); Venus over a
  socket reports none (Mesa fixes them at 0 there).

## Proposal (approved 22 Dec 2026, not built): a render node by name, Vulkan underneath

1. **Kernel** (config only): `UML_DMA_EMULATION`, `UML_IOMEM_EMULATION`,
   `DRM`, `DRM_VGEM` in our kernel. vgem is only the node's name and number:
   no buffer goes through it.
2. **Guest: a small Vulkan layer** (ours, in the initramfs, put in place by the
   relay as Mesa's settings already are), which fills
   `VkPhysicalDeviceDrmPropertiesEXT` of the Venus device with the render
   node's numbers. Then Zink, as GBM's driver (`MESA_LOADER_DRIVER_OVERRIDE=zink`
   for GBM, as for OpenGL now), takes the node, and GBM's buffers are Venus
   images, exported as the memory files we already show in windows.
3. **Relay** (`guest/init/windows.c`): `linux-dmabuf` version 4 with feedback,
   whose main device is the render node, linear format modifiers only.
4. **linoxs-window** stays as it is; the pictures arrive the way `vkcube`'s do.
5. **Fences:** Venus over our socket cannot pass fences out. Chromium should
   then wait for the GPU before it hands a picture over, as `vkcube` does now;
   if it refuses without fences, the next step is a sync_file from the relay.

Checks (`tools/gpu/browser-test.sh`): `gpu_compositing: enabled`, WebGL without
readback, a page scrolled and a WebGL scene drawn on the GPU, its frames a
second against Chromium on the CPU, measured; Chromium and Electron programs
(VS Code) still start where there is no GPU (`--no-gpu`, desktops without it).

### What could go wrong

- Chromium may want things this does not give: explicit fences, or modifiers
  other than linear. The first checks show it in a day; if so, step 5 or the
  larger way below.
- A Vulkan layer is a library for each distribution's C library (glibc
  distributions first; Alpine's musl would need a second build).
- Mesa's GBM over Zink is less used than over real drivers.

## Why it stopped (23 Dec 2026, same machine)

Found while building it, in the order found:

1. **vgem on the faux bus is invisible to libdrm.** Since Linux 6.14 vgem is
   a "faux" device. libdrm 2.4.124 (Debian 13) knows the pci, usb, platform,
   spi, host1x and virtio buses, not faux, so `drmGetDevice2` fails on
   `renderD128`. Zink takes a DRM device only after `drmGetDevice2` succeeds
   (`zink_render_rdev`), and then matches its numbers against the Vulkan
   device's (`zink_get_display_device`). Fixed in the trial by making vgem a
   platform device again (`0025-vgem-platform.patch`, 64 lines): libdrm
   then finds it through `MODALIAS=platform:vgem`. Not built into a kernel.
2. **GBM on vgem cannot allocate.** Mesa 25.0.7's GBM falls back to
   kms_swrast, whose "dumb" buffers the render node refuses (Permission
   denied); with `MESA_LOADER_DRIVER_OVERRIDE=zink` the same. This is what the
   Vulkan layer was meant to fix.
3. **The blocker: Venus over a socket cannot import a dma-buf.** In Mesa's
   Venus, the vtest renderer (what we use: `VN_DEBUG=vtest`) has
   `has_dma_buf_import = false`, no `create_from_dma_buf`, and clears the
   importable flag for dma-bufs. Chromium on Wayland allocates its buffers
   through GBM and then imports them into ANGLE on Vulkan, so even with a
   render node and the layer it fails at the import. A layer cannot add
   this: the import has to reach the Mac's side, through our socket, and
   Mesa's code for that is missing. So the design does not work with any
   distribution's Mesa.

Tried instead, **Chromium on X11 (Xwayland)**, where it draws into a window
surface and needs no GBM:

- Mesa's X11 presentation for Vulkan wants DRI3, which Xwayland offers only
  with a render node. With `MESA_VK_WSI_DEBUG=sw` Mesa draws on the GPU and
  presents by a CPU copy: `vkcube --wsi xcb` then runs on Venus (Apple M4
  Pro).
- Chromium 156 still composites with the CPU: "gl_surface_egl.cc:370 No
  suitable EGL configs found for initialization". Its window is depth 32
  (visual 0x218), the root's depth 24 (0x23); Chromium asks EGL for a config
  with the window's visual, and ANGLE's X11 configs likely carry only the
  root's. `--disable-transparent-visuals` did not change the result.
  Debian links ANGLE into Chromium (`libEGL.so` is a 6 KB stub), so it could
  not be queried on its own. Not settled; even if solved, every frame would
  be copied through the CPU.

Also seen: `linoxs gui -e VAR=x` did not reach the program's environment
(checked in `/proc/PID/environ`); `gui ... sh -c 'VAR=x exec prog'` does.
Not looked into.

## Options when it is taken up again

Estimates are for Claude working in a session, not a person; a person would
take several times as long. Likelihoods are judgement, not measured.

1. **Our own Venus in environments.** Build Mesa's Venus with dma-buf import
   over our socket (the relay's memory files already go to linoxs-gpu as
   dma-bufs; the import needs the same the other way), plus the import in
   linoxs-gpu, plus the render node (vgem patch, config) and the relay's
   `linux-dmabuf` feedback from the proposal. A driver library for each C
   library (glibc first), put in place of the distribution's for `gui`.
   About 1–2 days; likely to work, about 70%.
2. **virtio-gpu.** Linux's own virtio-gpu driver in our kernel, over UML's
   virtio transport (vhost-user over a socket, `VIRTIO_UML`), and the device
   on the Mac in linoxs-gpu (virglrenderer has the Venus side). The
   distributions' Mesa then works unchanged, with real fences and dma-bufs.
   Not yet checked: that our arm64 UML port has the transport, and that it
   can share GPU memory as virtio-gpu's blob resources need. About 3–6 days,
   more if either is missing; likely to work, about 85%.
3. **Finish the X11 route.** Find why ANGLE offers no config for Chromium's
   window (a Chromium built with its own ANGLE, or a depth-24 window). GPU
   compositing with a CPU copy of each frame. About half a day; about 40%.
4. **Wait for upstream:** Mesa's Venus may gain dma-buf import over vtest,
   and KosmicKrisp transform feedback (for Firefox's WebRender). Nothing to
   build; nothing promised.

## Not chosen (22 Dec 2026)

- **virtio-gpu in our kernel** (Linux's own driver over UML's virtio, and the
  device in linoxs-gpu): the complete way, with real fences and dma-bufs, and
  what Mesa expects without help. Weeks, not days; it stays the way forward if
  the small one runs into fences.
- **Our own DRM driver** with GBM-friendly buffers: kernel code of our own
  that Mesa would still not know.
- **vgem's buffers through `/dev/linoxs-share`**: would need a new way in our
  driver to find a dma-buf's pages, and Mesa would still allocate them with the
  CPU.
