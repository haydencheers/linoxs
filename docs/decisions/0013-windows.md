# 0013: Linux windows as Mac windows

Date: 2026-12-19. Status: accepted. The owner: "I don't want the gui to be
half assed x11 forwarding - do the metal wayland proxy thing". It covers the
plan's B.3a and B.3b.

## Decision

`linoxs gui NAME PROGRAM` runs a graphical program of an environment, and each
of its windows, menus and dialogs is a window of the Mac. Nothing is installed
on the Mac; the environment needs the program itself and nothing else.

    program -- Wayland --> relay (guest/init/windows.c, in the machine)
                             | the session channel (decision 0008)
                             v
    the machine's memory --> linoxs-window (window/, on the Mac) --> Metal

- **linoxs-window is the Wayland compositor**, our own, with AppKit and Metal
  only. A toplevel is an NSWindow, a popup a borderless one. It is a separate
  program that links nothing of the kernel or the host.
- **The relay knows no Wayland.** It passes bytes on, and gives numbers to the
  file descriptors in them, which cannot cross. Shared memory, pipes, the
  keyboard layout.
- **Pictures do not cross the channel.** The machine's memory is one shared
  memory object on the Mac. A small driver, /dev/linoxs-share (os-linoxs/
  share.c), pins the pages of a program's shared memory and says where they are
  in it. linoxs-window maps those pages and copies what a program says has
  changed into a Metal texture. One copy, as every compositor makes for
  wl_shm; the program gets its buffer back at once.
- The memory's descriptor goes from linoxs-vm to the environment's keeper, and
  from it to `linoxs gui`, over Unix sockets that only the owner can open.

## What feels like the Mac

- Title bars: the Mac's, when the program agrees (GTK 3, Qt). Programs that
  draw their own (GNOME's) keep it, in a window with the Mac's shape, shadow
  and edges.
- Cmd is Control, so Cmd-C, Cmd-V, Cmd-W do what they should. The keyboard
  layout is the Mac's current one, with Option's characters and dead keys.
- One clipboard, for text and pictures. Drags between Linux windows. Retina.

## Measured

M4 Pro, macOS 26.7.3, the environment running, windows not shown (test mode,
a timer of 60 a second in place of the screen), one run of 3 s each:

| | windows drawn/s | copied | each copy | of a core |
|---|---|---|---|---|
| Thunar, 1200 x 800 at 2x, scrolling | 60 | 290 MB/s | 0.33 ms | 2.0% |
| foot, 1200 x 800 at 2x, printing | 60 | 912 MB/s | 0.69 ms | 4.1% |

60 is the timer's limit, not linoxs's. From the command to the first window:
Thunar 133 ms, PCManFM-Qt 169 ms, Nautilus 129 ms (one run each). As root,
Nautilus takes 7 s: it stops for that long to warn about it.

## A Mac app for each program

macOS takes a program's name in the Dock from an app bundle, and keeps only
apps there. So linoxs makes one for each program (`window/app.m`):

- The relay finds the `.desktop` file whose `Exec` is what was asked for and
  sends its name, command, actions and icon before anything else (`W_APP`,
  `W_ICON`). linoxs-window then writes `envs/NAME/apps/Name.app` if it is not
  there or differs, and becomes it (`execv`, same descriptors). A program
  without such a file has no app, and a window symbol as its icon.
- The app has a clone of linoxs-window, the icon as `.icns`, and in its
  `Info.plist` the command: `linoxs gui`'s options as they were given, and the
  file's `Exec`. So a value given with `-e` is in that file, in the owner's
  directory. The app is signed ad hoc with macOS's own `codesign`.
- Started from the Dock, it is the app that starts `linoxs gui`, with the
  channel's descriptors in `LINOXS_GUI_FDS`; the memory's comes back over a
  socket. The environment's name is read from the app's path, so `linoxs
  rename` does no harm. An app made by another build of linoxs-window takes
  the present one first. If the program fails before it has a window, an alert
  shows what linoxs said.
- The Dock's menu: macOS lists the windows; over them are "New Window" (`Exec`
  again) and the file's actions (`W_RUN`). They run in the same session, with
  the same D-Bus, so a running program opens the window itself. For that the
  relay starts `dbus-daemon` in place of `dbus-run-session`, which tells the
  address only to the one program.

Two `linoxs gui` of one program are two processes, and two icons in the Dock
(plan S.4: one session for all).

## Not chosen

- **X11 over the network, XQuartz, VNC**: a first version with VNC was written
  and deleted the same day. One window for all, no sharp text without tricks,
  more to install, pictures through a pipe.
- **Textures directly on the program's memory** (no copy at all): then the
  program has to wait for the GPU before it draws again, and toolkits make a
  copy instead. The copy costs 2 to 4% of a core.

## Limits

- Programs draw with the CPU; no OpenGL or Vulkan on the GPU (plan B.3c).
- Programs that know only X11 do not work yet (Xwayland would be the way).
- No input methods (Chinese, Japanese), no touch, no sound, no drags between
  Linux windows and the Mac's. A window
  cannot be wider or higher than 16384 pixels (Metal's limit).
- linoxs-window can read all of its machine's memory. It is ours and runs as
  the owner, as the machine itself does.
- Seen on the real screen: opening, coming to the front, menus, sizes, 60
  frames a second (180 in 3 s, foot at 1200 x 800 at 2x, a 60 Hz display). Not
  tried there yet: the Mac's own mouse and keyboard, moving and resizing by
  hand, full screen, the pointer's shapes. The tests call the functions that
  those events call.
