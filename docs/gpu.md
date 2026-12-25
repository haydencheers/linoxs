# How Linux programs draw on the Mac's GPU

Since 23 Dec 2026 (decision [0025](decisions/0025-browser-gpu.md); before that
[0014](decisions/0014-gpu.md)). The last part says what another kernel run as a
macOS process can take over.

## In one picture

```
in the VM (EL0, no kernel)          on the Mac
──────────────────────────          ─────────────────────────────────────────────
program                             linoxs-vm: the Linux kernel, a process
  Vulkan ─┐                           drm/virtio (Linux's virtio-gpu driver)
  Chromium├─ Venus (Mesa's own,        │ virtqueues, in the machine's memory
  Zink ───┘  from the distribution)    │ kicks and interrupts: a socket (vhost-user)
      │  ioctls on /dev/dri/renderD128 ▼
      │                             linoxs-gpu --device     queues, memory, fences
      │                                │ a socket for each program's context
      │                                ▼
      │                             linoxs-gpu --renderer   one process a program,
      │   the command ring and         virglrenderer's Venus ── KosmicKrisp ── Metal
      └── all shared memory ─────────► in a macOS sandbox
          ("the window")
                                    linoxs-window: a finished picture is in the
                                       window too; a Metal texture lies on it
```

Venus sends Vulkan calls as bytes. **Most of them never pass the kernel:** a
program writes them into a ring in shared memory, and a thread of its renderer
reads them there. The kernel's part is to open a context, make memory, and
pass on fences.

## The window: memory that both sides have

All of a machine's memory is one POSIX shared memory object, which linoxs-vm
maps, and which is mapped into the VM once, at the start (`architecture.md`).
The object is longer than the machine's memory, by *the window*:

```
file offset 0                 mem=                          mem= + window=
      │  the machine's RAM     │  the window (half the Mac's memory, sparse)  │
```

- It is no RAM: Linux has no `struct page` for it and never allocates from it.
- It costs nothing until used: the object is sparse, and the VM's second-stage
  mapping for all of it is made once at the start.
- It is at the same distance from everything as RAM is: a physical address is a
  file offset, in the kernel's linear mapping, in the VM and in the file.

**linoxs-gpu gives out pieces of it.** Every buffer that a program shares with
the GPU is a piece: the command ring, host-visible Vulkan memory, pictures for
windows. The renderer maps the piece's file offset and hands it to the Mac's
Vulkan driver as host memory (`VK_EXT_external_memory_host`). The kernel maps
the same piece into the program by changing only the program's own page table.

Others go the other way: the GPU driver allocates, and the memory is mapped
into the VM when it appears. That needs a descriptor of the driver's memory,
which Metal does not give, and a change of the VM's mapping for each buffer.

What is freed is cleared with `MADV_ZERO` and given back with
`MADV_FREE_REUSABLE` (`gpu/device.c`), so the next program gets zeroes and the
Mac its memory. On shared memory `MADV_FREE_REUSABLE` alone left the contents
in place, and `MS_KILLPAGES` did too (tried on macOS 26.7.3).

**Limits.** All programs of a machine together can share a quarter of the
Mac's memory with the GPU, and commands an eighth of that more, so that
a full GPU gives errors and not dead programs. Memory that only the GPU uses
(textures, render targets) is the driver's own, another quarter at most. None of
it counts against `-m`.

## The device

`/dev/dri/renderD128` is Linux's own virtio-gpu driver
(`drivers/gpu/drm/virtio`) over UML's own virtio transport
(`arch/um/drivers/virtio_uml.c`), which speaks *vhost-user*: messages over a
Unix socket, with the queues themselves in shared memory. macOS has all it
needs but `eventfd`, so kicks and interrupts go as messages too ("in-band
notifications", a feature of the protocol).

**It is there from the first program that wants it.** `linoxs gui` has the init
process write `linoxs-gpu:16` to `/sys/module/virtio_uml/parameters/device`
(`guest/init/gpu.c`). The kernel "connects" to that name, and linoxs-vm
starts linoxs-gpu with one end of a socket pair (`host/os-darwin/gpu.c`).
`linoxs run`, `shell`, `exec` and `ssh` do so too, in an environment (not a
container) that has Mesa's Vulkan driver for it (Debian's
`mesa-vulkan-drivers`), so that a program needs no window first. That adds
6 to 12 ms to the first program after a start, nothing to the next ones, and
about 12 MB on the Mac (M4 Pro, macOS 26.7.3: medians of five starts of two
environments; `footprint` of the three processes). Other machines have no such
process. There is no display (no KMS),
only a render node, for every user.

**Our changes to the kernel's drivers** (in `kernel/patches/`):

| Where | What |
|---|---|
| `arch/um/kernel/physmem.c` and its neighbours | the window, `window=SIZE` on the command line |
| `virtio_uml.c` | offers the window as virtio's *host-visible region*; its `device` parameter can be written |
| `drm/virtio` | a feature bit of ours, `VIRTIO_GPU_F_LINOXS_PLACES`: **the device** says where in the region a buffer is, not the driver. Without it the driver picks the place, and the device would have to move memory there. Shared buffers can also always be mapped by programs, as each has a place |
| `os-linoxs/share.c` | `/dev/linoxs-share` gives page numbers for the window too |

A distribution's Mesa sees an ordinary virtio-gpu. Nothing in an environment
is changed or added.

## The processes on the Mac

| Process | Does | May |
|---|---|---|
| `linoxs-gpu --device` | the two queues, the window's pieces, which program has which buffer, fences. Never looks at a drawing command | nothing: no file, no GPU, no network |
| a second `--device` | starts renderers, and only that, as the first may not | whatever the user may; it takes single bytes from the first |
| `linoxs-gpu --renderer`, one for each context | runs a program's Vulkan calls (`gpu/virglrenderer`, `gpu/vulkan.c`) | the GPU, the system's files, a shader cache of its own |

**One renderer is always waiting**, for a program that has not come yet: a new
one takes about a tenth of a second until it can draw. It holds about 5 MB.
When a program takes it, the next is started.

Why one a program: what a program sends can crash a driver. Then that renderer
ends, the device answers what it owed, and only that program ends. If the
device itself ends, all programs that draw end, the machine goes on, and the
next `linoxs gui` gets a new device (`gpu-test.sh` kills both).

A renderer has the machine's whole memory file, as shared memory on macOS
cannot be handed over in parts. So a program that took over its renderer could
write anywhere in *its own machine*, but not reach the Mac's files.

The messages between device and renderer are in `gpu/gpu.h`: twelve kinds, with
a fixed header.

### `gpu/vulkan.c`: what KosmicKrisp lacks

It sits between virglrenderer and the driver and plays what Linux expects:

- Memory types: one that programs can see (pieces of the window), one that only
  the GPU has.
- **dma-bufs**, by which Linux programs hand each other buffers: here a number
  that stands for a piece of the window. When a second program imports one, the
  device tells its renderer the place, and the renderer maps it. No copy.
- **Shaders that put integers into float outputs**, as Mesa's own for uploads do:
  Metal draws nothing then, so they get integer outputs (`gpu/spirv.c`).
- **The length of rows** in linear pictures: always a multiple of 256 bytes, as
  Mesa's code for windows has them. Metal's own minimum is 16, and OpenGL
  programs behind an X server came out sheared. The driver asks Metal, and
  linoxs-gpu changes that answer in its own process (`row_length`). A picture
  with rows of another length is refused, not shown wrongly.
- **Modifiers** (how a picture lies in memory): only "linear", rows one after
  another.

## A picture's way to a window

1. A program asks the compositor which device to use: `linux-dmabuf` version 4
   names `/dev/dri/renderD128`. The relay in the machine told linoxs-window its
   number (`W_GPU` in `guest/init/windows.h`).
2. It makes a buffer: Vulkan programs through Venus, Chromium through GBM,
   which is Zink on Venus. It is a piece of the window, with a dma-buf.
3. It draws, **waits for the GPU**, and hands the dma-buf over. Mesa's Venus and
   Chromium both wait themselves when a compositor has no explicit fences, as
   ours.
4. The relay asks `/dev/linoxs-share` for the page numbers and sends them.
   linoxs-window maps these pages of the file and puts a Metal texture on them.
   The relay keeps the dma-buf open for as long as the window has them.

## Fences

A `SUBMIT` can carry a fence with a timeline. The renderer waits for the GPU on
a thread for each timeline and reports; the device then completes the request
in the virtqueue, and Linux signals the `dma_fence` behind `sync_file`
descriptors, `poll` and `vkWaitForFences`.

## Which programs use it

- **Vulkan:** all, if the environment has Mesa's Vulkan drivers.
- **GTK 4** from 4.14: with Vulkan, by itself.
- **Chromium and what is built on it** (Electron, other browsers): by itself.
  The relay recognises them by their files and starts them with
  `--use-angle=vulkan`, and Mesa's GBM on Zink (`chromium_words` in
  `guest/init/gpu.c`). Flags of the user's own win: `--disable-gpu` or
  `--use-angle=...` turns this off. Only for what `linoxs gui` starts; in a desktop,
  see there.
- **Desktops** (`linoxs desktop`): the desktop itself (labwc, KWin, GNOME Shell in
  cage) and all that it starts, browsers too, by variables that the session sets
  (`cli/linoxs-desktop.sh`). So **all OpenGL in a desktop is the GPU's, version
  3.3 without transform feedback**; the CPU has 4.5. A program that needs more:
  `env -u MESA_LOADER_DRIVER_OVERRIDE -u MESA_GL_VERSION_OVERRIDE -u MESA_GLES_VERSION_OVERRIDE LIBGL_ALWAYS_SOFTWARE=1 PROGRAM`,
  or the whole desktop with the CPU: `linoxs desktop -e LINOXS_OPENGL=cpu NAME`.
  If the renderers of a desktop die (killed, to try it), GNOME ends; Xfce's and
  Plasma's windows stay open, and whether they still draw was not looked at.
  `linoxs env stop` and `env start` work after it.
- **OpenGL** elsewhere: the CPU's, unless asked for with `-e LINOXS_OPENGL=gpu`, as
  Homebrew's KosmicKrisp allows 2.1 only. One built from an unreleased Mesa
  change gives 3.3; linoxs does not build it (decision 0014, "OpenGL 3").
- **Firefox** and what is built on it: by itself. It wants OpenGL 3, and Zink says
  2.1 only for want of transform feedback, so the relay has Zink say 3.3
  (`firefox_env` in `guest/init/gpu.c`). **What does not work:** WebGL 2 pages that
  use transform feedback get zeros and an error; Firefox goes on.
  `-e LINOXS_OPENGL=cpu` draws with the CPU, where they work.

`LINOXS_GPU_DRIVER=/none linoxs gui ...` draws with the CPU.

## When something is wrong

After linoxs-gpu's device has ended, `dmesg` has a warning from
`drm_mm_takedown`: the kernel's driver had buffers left as its device went. It
is a small leak in that machine and has no other effect that we saw.

- `linoxs env exec -u root NAME dmesg`: the kernel's side.
- The environment's `log` file: linoxs-gpu's messages.
- `vulkaninfo --summary` in the environment should name "Virtio-GPU Venus
  (Apple ...)".
- `tools/gpu/gpu-test.sh`, `tools/gpu/browser-test.sh`.

## For another kernel in a macOS process

For liberoxs, whose kernel is NT's, or any other with the same shape: a kernel
in a process on macOS, and programs in a VM without one.

**Can be used as it is:**

- `gpu/main.c`, `gpu/vulkan.c`, `gpu/virglrenderer/`: the renderer knows nothing
  of Linux. It wants the memory file, a socket for `struct msg`, and an array
  for counting; `gpu/gpu.h` is the whole interface.
- The window: a tail on the memory file, mapped once at the start. It needs
  only that all of the guest's memory is one shared memory object, and that the
  kernel can map a page of it that is not RAM into a program (in NT:
  `MmMapIoSpace`-like views of physical memory, without PFN database entries).
- From `gpu/device.c`: the piece allocator, contexts, the spawner, resources and
  fences.
- The rules on processes, sandboxes and limits, and what the tests check.

**Is Linux's:**

- vhost-user and virtqueues (`kicked`, `answer`, `device_main` in `device.c`).
  An own kernel can call the same functions directly: make a context, make a
  buffer, submit with a fence, map.
- `drm/virtio` and Mesa's Venus above it.

**What liberoxs would have to find first: who speaks Venus on Windows' side.**
The renderer takes Venus commands, so a Vulkan driver for Windows programs has to
produce them. Mesa's Venus is built for Linux and Android; it reaches the
kernel through one file with about twenty functions (`vn_renderer.h`: create
shared memory, submit, wait, create and import a buffer), and that is what a
port would replace, with calls to a small kernel driver. Direct3D would come on
top by DXVK and vkd3d-proton, which are Windows DLLs that need a Vulkan driver.
That needs more of Vulkan than KosmicKrisp offers today: DXVK uses
transform feedback, for one. None of this has been tried.

A shorter way to a first picture, also untried: give the renderer's process
another command stream than Venus's, and keep the window, the processes and the
messages.
