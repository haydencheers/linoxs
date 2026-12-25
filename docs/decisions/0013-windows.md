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
  without such a file has no app, and as its icon the one of its window's app
  id (`set_app_id`), or else a window symbol.
- A window's own icon (`xdg_toplevel_icon_v1`, 23 Dec 2026): a name in the
  environment's themes, looked up by the relay as an app id is, or pictures,
  of which the largest becomes a PNG on the Mac. It comes before its app id's,
  and after the Mac app's own. Tested in `window-test.py` with
  `tools/window/icon-client.c`, a window that has only that.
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

### In Spotlight and the Apps view (20 Dec 2026)

`linoxs apps NAME` makes the app for every program of an environment that has
windows, run before or not, in `~/Applications/Linux/NAME`, where Spotlight
looks (`cli/apps.c`). The hidden ones in `envs/NAME/apps` are then not used any
more, but stay, as one may be in the Dock.

- **Which programs:** the relay goes through the `.desktop` files, a user's own
  before the system's. Left out are those that are hidden, for a terminal, for
  one desktop only (`OnlyShowIn`), or whose program is not there. Programs that
  know only X11 cannot be told apart: they get an app, which needs Xwayland in
  the environment (below).
- **Options** given to `linoxs apps` (`-u`, `-e`) are kept for all its apps. A
  later `linoxs gui` with others does not change them.
- **Which environment:** each app has a random key, and so has the
  environment's file `mac-apps`. So `linoxs rename` does no harm; it renames the
  folder too. `linoxs rm` and `linoxs apps --rm` delete only apps with the key,
  and the folder if nothing else is in it. An app that is left over says that
  its environment has gone.
- **Two environments with the same program:** Spotlight shows no folder, so the
  second one's is "Files (NAME)".
- **Packages:** at the end of each session the machine's init says what state
  the system's folders of `.desktop` files are in. If that has changed, `linoxs
  shell`, `run`, `exec` and `gui` bring the apps up to date when they end. A
  program that a user installs for themself only needs `linoxs apps NAME` again.
- 12 programs take 0.5 s the first time (one run, the environment stopped).
  Spotlight had them about a second later.

### Programs that another starts (21 Dec 2026)

A program started from another's window (Mousepad from Thunar, a program
typed in a terminal) connects to the same session, so its windows were in the
first program's Mac process, under its icon. Now process 1's relay looks at
each program that connects after the first: if it has a `.desktop` entry of
its own (not the session's program's, nor the first's), its connection is
held, unread, and the Mac asked (`W_SPLIT`). linoxs-window starts `linoxs gui
-e LINOXS_ADOPT=PATH NAME` with the program's own command line, as it was
started itself; that session's relay takes the connection from `PATH` (a
socket under `/tmp`, by `SCM_RIGHTS`), so nothing of it has been read yet, and
waits for the program's end instead of starting it. It becomes that program's
Mac app, with its name and icon. Unasked for after 20 s, or declined, it stays.

- All connections of one process go to the one Mac app: those it opens while
  held go with it, and later ones follow over the same socket, which stays
  open. GTK 4 with Mesa's drivers opens three as it tries its renderers; each
  was split on its own at first, which gave three Dock icons that hung.
- A program matches an entry also under another name of the same file: D-Bus
  starts Thunar as `/usr/bin/Thunar`, a link to the `thunar` of its entry (as
  when Firefox shows a folder).
- Helpers without an entry of their own stay with their program.
- Only Wayland programs: X11 programs all come through one Xwayland.
- When the first ends, what was handed on is not ended with it, and neither
  is the session's D-Bus (GTK's programs end without it) nor its directory:
  these stay until the environment stops.
- Not in a whole desktop (`LINOXS_SPLIT=0`, decision 0019, or a session
  whose program is the desktop's entry, as from its Mac app).
- Test: `tools/window/split-test.py` (foot, then Thunar from it; either
  closed first; GNOME Calculator's three connections in one app).

## Drags and files (22 Dec 2026)

Each Linux program is its own Mac process (above), so a drag that stayed
inside one linoxs-window could not reach another program's window. Now a
Linux drag becomes the Mac's own drag, and every Linux window takes drops
(`window/mac.m`, files in `window/drop.m`):

- **Out of a Linux window.** When a program starts a drag with data, we ask
  it at once for the types that the Mac's drag carries (files, text, HTML,
  PNG, links), and within half a second start a Mac drag with them. On the
  pasteboard, as `org.linoxs.drag`: the environment and what the program
  gave of each type. For other Mac programs: text, HTML, PNG, links, and for
  each file either its Mac path, if it is in a folder that the environment
  shares (`-v`), or a file promise, which the Finder has kept by `linoxs cp`
  when it is dropped.
- **Into a Linux window**, from anywhere: the window's surface under the
  pointer gets a Wayland drag offer. From a program of the same environment
  it is what that program gave, so Thunar's file reaches Mousepad as
  `/home/user/demo/licence.txt` and moves between two Thunars stay moves. From
  the Mac (or another environment): a file in a shared folder under its path
  in the machine; any other has its folder shared with `linoxs share`, at the
  same path, and is opened there, so what the program saves is in the Mac's
  file (decision 0023). Only where that would share too much (`/`, the home
  folder, a disk's top, `/private/tmp`), and for promised files, is it copied
  into `~/Dropped` with `linoxs cp`, as the program's user. The relay picks
  free names there and makes them empty first (`W_DROP`), so that two
  `notes.txt` become `notes.txt` and `notes (2).txt`. Promised files (from
  Mail, Photos, another environment) are kept in a temporary folder first.
- **While the drag only hovers**, file managers already ask what is dragged, to
  say whether they take it (found 25 Dec 2026: Thunar and Dolphin took no Mac
  file). They are told the paths the files will have, and nothing is shared or
  copied until the drop; the drop is told to the program once the files are
  there. A file that would be copied into `~/Dropped` has no path to tell, so a
  file manager does not take one that lies right in the home folder or `/tmp`.
  An editor, which asks after the drop, does.
- Dolphin then asks "Move Here, Copy Here, Link Here". **Move Here moves the
  Mac's own file** into Linux, and Link Here makes a link that works only while
  the folder is shared.
- A drag within one program without data (moving a tab) stays as before.

**Dock and Open With.** Each app's `Info.plist` lists the Mac's types for its
`.desktop` file's `MimeType` (`CFBundleDocumentTypes`, rank `Alternate`, so it
is never the Mac's choice by itself), and `LinoxsOpen`, its `Exec` with `%f`,
`%F`, `%u` or `%U`. So the Dock takes files dropped on its icon, and the
Finder's Open With lists it. The files come in as for a drop, and `Exec` runs
with them in the program's session (`W_RUN` with words): GTK and Qt programs
that run once hand them to the window already open. Started by the files, the
app starts `linoxs gui -e LINOXS_OPEN_WAIT=1`: the program waits for its words
(up to 60 s), so it starts with the file instead of empty. This is Linux's own
way too: docks, file managers and "Open With" there read the same two keys.

- Apps made before this get the types after the next session of their
  environment ends (`APPS_MADE` in `cli/apps.c`), or with `linoxs apps NAME`;
  the relay that sends them is the machine's init, so a running environment
  needs `linoxs env stop` first.
- Test: `tools/window/drop-test.py` (16 checks): a Mac file dropped on
  Mousepad, twice; a file and a folder into Thunar; a file of a shared folder; Thunar's drag as the Mac sees
  it, and kept as a promise; that drag dropped on Mousepad, another app; a
  file from the Dock, with the program running and starting it. The tests
  call the functions that the Mac's drag calls, on pasteboards of their own;
  the Mac's drag itself, with the real mouse, is to be tried by hand.

## The menu bar

Linux programs share their menus over D-Bus, in two ways, and hide their own
menu bar if somebody shows it:

- **Qt** (`com.canonical.dbusmenu`) looks when it starts whether the name
  `com.canonical.AppMenu.Registrar` has an owner.
- **GTK** (`org.gtk.Menus`, `org.gtk.Actions`) is told by the Wayland
  extension `gtk_shell1`, which also names the window's menus. Few programs use
  it: Mousepad does. For others, such as Thunar and Geany, Debian's
  `appmenu-gtk3-module` reads the menus out of the window; the relay sets
  `GTK_MODULES` if it is installed.

The relay joins the session's D-Bus and takes the registrar's name before the
program starts, then only passes bytes (`W_BUS`). `window/bus.m` speaks D-Bus
and `window/menus.m` builds the menus, so that nothing more is needed in the
environment. GNOME's programs (Nautilus) share no menu bar, as they have none.

- Qt on Wayland and the GTK module do not say which window a menu bar is for.
  Menu bars of a process go to its windows in the order in which both were
  made, without dialogs. A program with a window without menus before one with
  menus would get them wrong; none seen so far.
- Shortcuts in these menus are only shown. The keys go to the program, which
  knows what they mean where the keyboard is.
- Without menus of the program's own there is Edit, whose items are keys
  (Control-Z, -X, -C, -V, -A). In a terminal (`Categories` has
  `TerminalEmulator`) Cmd-C and Cmd-V are Control-Shift-C and -V, so that Copy
  does not interrupt; Control-C does, as ever.
- A program that puts itself in the background before it has a window (Kate)
  is waited for, up to 100 turns of the relay's loop, as long as a process of
  its is there.

## Links and notifications

Plan S.5. `window/notify.m`, `start_links` in `guest/init/windows.c`.

- **Links.** A web or mail address that a program in a window opens, with
  `xdg-open`, GLib, Qt or `$BROWSER`, opens in the Mac's browser or mail program.
  For this the programs find a handler of ours before others; if the user has
  chosen a browser in Linux (`xdg-settings`), that one wins. The Mac takes only
  `http`, `https` and `mailto`, and no more than 5 in 10 seconds: a program in
  Linux shall not be able to start others on the Mac or to flood it.
- **Notifications.** The window program is `org.freedesktop.Notifications` on the
  D-Bus of the session and shows them as macOS's, with the program's own icon, as
  it is a Mac app. Buttons and clicks go back to the program. macOS asks the user
  once for each app whether it may, at its first notification. Pictures in a
  notification, urgency and how long it stays are not passed on.
- Where windows share a D-Bus (`--init systemd`, decision 0016), the first window
  program shows the notifications of all; the line below the title names the
  program if it is another. They share one pipe for links too, in the login's own
  directory: what D-Bus has started, such as a portal, outlives the window for
  which it was.

Programs without a window (`linoxs shell`, `linoxs run ENVIRONMENT`) reach the Mac's
browser too, through `$BROWSER`, which is what `xdg-open`, Python's `webbrowser`, npm
and `gh` use there. It is a small program that writes to a pipe of our process 1
(`/dev/linoxs`), which hands the link to the latest `linoxs` in a terminal; that
opens it, under the same two limits. With no such terminal open, the link is
dropped. A `$BROWSER` of the user's own stays. Not for containers, whose environment
is docker's, and no notifications: those need a window program.

A page that sends the browser back to a port of the program (as sign-ins do) finds
it only if that port is published (`-p`).

## Programs that know only X11

(Plan G.8, 20 Dec 2026.) The environment needs its distribution's `xwayland`;
the rest comes by itself.

- The relay makes the two sockets of a display and sets `DISPLAY`. Only when a
  program connects does it ask the Mac for `x11.tar` (`W_X11`, 10 MB), and
  starts the `xwayland-satellite` in it. That starts Xwayland, is its window
  manager, and shows each X11 window as a Wayland window of ours. So titles,
  pop-up menus, dialogs and the clipboard work as for other programs, and a
  program for Wayland costs nothing more.
- **Why this one:** tried in Fedora first, it needed nothing new of
  `window/server.m`. But Debian 13, Ubuntu 26.04 and Debian's unstable version
  do not have it (Fedora 43 and Alpine do). So `tools/guest/x11.sh` builds it
  from Fedora's source package, with the loader and libraries that it needs to
  run anywhere, and with a patch for two bugs: one ended all X11
  programs, the other left Java dialogs without keyboard (docs/upstream-bugs.md,
  20 and 21). It is under MPL-2.0 and a separate program; the
  `PACKAGES` file in the archive lists all parts with their licences.
- **Sizes:** the satellite shows X11 windows in real pixels, so they are sharp,
  and says what the scale is (`Xft.dpi`). GTK 2 follows for text. Java is told
  with `J2D_UISCALE`, from the last screen that linoxs-window saw (the store's
  file `scale`). xterm gets a font that can be scaled, in a file of X resources
  that the user's own `.Xresources` come after.
- Java also needs `_JAVA_AWT_WM_NONREPARENTING=1`, or it does not hear of a new
  size.
- Surfaces are now told their screen before their first picture. Before, some
  windows opened at twice their size and then shrank.
- Without Xwayland a program that ends with an error and without a window gets
  a line that names the package.
- `LINOXS_X11_LOG=1` (with `-e`) shows what the satellite and Xwayland say.

From the command to xterm's window, Xwayland's start included: 144 ms (140 to
161); a small Swing program: 245 ms (234 to 536). Median of seven runs on the M4
Pro with macOS 26.7.3, environment running, files read before.

## Not chosen

- **X11 over the network, XQuartz, VNC**: a first version with VNC was written
  and deleted the same day. One window for all, no sharp text without tricks,
  more to install, pictures through a pipe.
- **Textures directly on the program's memory** (no copy at all): then the
  program has to wait for the GPU before it draws again, and toolkits make a
  copy instead. The copy costs 2 to 4% of a core.

## Limits

- Programs draw with the CPU; no OpenGL or Vulkan on the GPU (plan B.3c).
- X11 programs draw with the CPU: Xwayland wants a `/dev/dri` for the GPU. Those
  that know nothing of scaling (xclock, xeyes) are sharp but half as large on a
  Retina screen.
- No input methods (Chinese, Japanese), no touch, no sound. A file dropped
  from the Mac right in the home folder, `/`, `/private/tmp` or a disk's top
  is a copy in `~/Dropped`: changes stay there. A window
  cannot be wider or higher than 16384 pixels (Metal's limit).
- linoxs-window can read all of its machine's memory. It is ours and runs as
  the owner, as the machine itself does.
- Seen on the real screen: opening, coming to the front, menus, sizes, 60
  frames a second (180 in 3 s, foot at 1200 x 800 at 2x, a 60 Hz display). Not
  tried there yet: the Mac's own mouse and keyboard, moving and resizing by
  hand, full screen, the pointer's shapes. The tests call the functions that
  those events call.
