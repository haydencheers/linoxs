# 0025: Browsers on the GPU (plan R.12)

Status: **proposed, 22 Dec 2026; waits for the owner's approval**, as R.12
asks, because it changes the kernel.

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

## Proposal: a render node by name, Vulkan underneath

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

## Not chosen (now)

- **virtio-gpu in our kernel** (Linux's own driver over UML's virtio, and the
  device in linoxs-gpu): the complete way, with real fences and dma-bufs, and
  what Mesa expects without help. Weeks, not days; it stays the way forward if
  the small one runs into fences.
- **Our own DRM driver** with GBM-friendly buffers: kernel code of our own
  that Mesa would still not know.
- **vgem's buffers through `/dev/linoxs-share`**: would need a new way in our
  driver to find a dma-buf's pages, and Mesa would still allocate them with the
  CPU.
