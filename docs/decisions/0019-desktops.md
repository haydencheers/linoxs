# 0019: Whole desktops in one window

Status: built, 21 Dec 2026. Asked for by the owner: "an automated way of
spinning up a plasma, xfce, or gnome window".

## What

`linoxs desktop new NAME xfce|plasma|gnome` makes an environment from
debian:13 with that desktop; `linoxs desktop NAME [WxH]` opens it. The desktop
is nested: its own compositor runs as one window of linoxs's (decision 0013),
and its panels and windows are inside that window, not Mac windows. For a Linux
program as a Mac window, `linoxs gui` stays the way.

`cli/linoxs-desktop.sh` (installed as `linoxs-desktop`, run for the word
`desktop`) installs the packages and writes `/usr/local/bin/linoxs-desktop` in
the environment, which starts it; `$LINOXS_HOME/envs/NAME/desktop` says which,
and `linoxs ls --format json` shows it (for the Mac app).

| Desktop | Nested how | Note |
|---|---|---|
| Xfce | `startxfce4 --wayland`, which runs labwc (wlroots) on the Wayland backend | about 270 MB of memory |
| KDE Plasma 6 | `kwin_wayland --wayland-display`, then `plasmashell` in it | about 700 MB |
| GNOME 48 | `gnome-shell --nested`, in `cage` | needs systemd: made with `--init systemd` |

They draw on the Mac's GPU since 23 Dec 2026 ([0025](0025-browser-gpu.md),
[gpu.md](../gpu.md)), or with the processor (pixman, Qt Quick's software renderer,
llvmpipe) if there is no GPU for Linux programs, no Venus in the environment, or
`-e LINOXS_OPENGL=cpu`.

Variables (23 Dec 2026): `linoxs desktop -e NAME[=VALUE] --env-file FILE NAME`,
before or after NAME, as `gui`'s. The desktop's programs inherit them from
the session, except those that D-Bus or systemd start (GNOME's Terminal,
Plasma's KRunner and what it starts): the session also gives their names to
`dbus-update-activation-environment`. With systemd, that is the user's
manager, so its services in other `gui` windows see them too.

## GNOME

GNOME 48's nested mode draws into an X11 window. Tried, in order:

- Through linoxs's own X (Xwayland behind xwayland-satellite): GNOME started
  in about half of the runs. In the others, xwayland-satellite ended while
  GNOME read the keyboard (`XkbGetIndicatorMap request failed`).
- A rootful Xwayland of its own (`-geometry`): Xwayland crashed (null pointer)
  when GNOME asked for the keyboard, unless also `-hidpi` and a window of
  twice the size, which is of no use.
- In `cage`, a compositor that shows one program filling its window, with its
  own Xwayland: started every time, in about ten runs. That is what is used.

**Its size.** GNOME's nested mode takes its screen's size from a list of
modes given when it starts (`MUTTER_DEBUG_DUMMY_MODE_SPECS`), and keeps it
when its window changes: black bars when the Mac window grew. It is now given a
grid of modes, every 40 pixels up to 5120x2880 (only gnome-shell has them: 70
KB of variables in cage's would hide `LINOXS_WINDOW_SIZE`), and
`/usr/local/bin/linoxs-gnome-session` (gjs, which GNOME Shell brings) watches
the size of cage's X screen, which is the window's, and switches GNOME to the
largest mode that fits (`org.gnome.Mutter.DisplayConfig`). So up to 39 pixels
at the right and bottom can stay black. GNOME's display settings list all the
modes.

**Logging out.** GNOME runs without its session manager (gnome-session would
start it as a full display server), so its Log Out and Power Off went nowhere.
`linoxs-gnome-session` also answers as `org.gnome.SessionManager`: Log Out,
Power Off and Restart end gnome-shell (3 s, then at once), and with it cage
and the window. At once, without GNOME's own question: its dialog
(EndSessionDialog) is drawn but never finishes opening in nested GNOME, so it
could not be confirmed. Programs are not asked about unsaved work.

Without systemd GNOME stops at once (it asks logind for the session). It needs
a session bus of its own (`dbus-run-session`): with the environment's,
programs it starts (Terminal) did not appear in it. And a UTF-8 locale:
GNOME's Terminal will not start without one (exit status 8).

## Changes elsewhere

- **The window's first size.** wlroots compositors (labwc, cage) take the
  size of the first configure, or 1280x720 if it is none, and nothing they
  have can ask for another. A program may now ask with
  `LINOXS_WINDOW_SIZE=WxH`: process 1 reads it from the client's environment
  when it connects and sends it with `W_CLIENT`; the Mac's window is
  configured to it, and set to it again when it first shows, since a wlroots
  output takes no size before its first picture.
- **`/tmp/.X11-unix` is root's** before a session with windows begins: an X
  server (labwc's Xwayland) refuses one that a user's X server left.
- **The window's title**, "Xfce: NAME": `LINOXS_WINDOW_TITLE`, read as the size
  is. KWin has a file capability (`cap_sys_nice`), so its variables cannot be
  read; then those of the program that `linoxs gui` started stand for it.
- **Its app**: an entry `linoxs-desktop.desktop` in the environment (Name "KDE
  Plasma (NAME)", the desktop's own logo; hidden in the desktops themselves),
  which `linoxs gui` finds by its Exec, as for any program: the name in the
  menu bar and the icon in the Dock. `linoxs apps NAME` makes a Mac app of it, and first gives the entry to a desktop made before there was one.
- **The clipboard.** None of the three nested compositors passes it between
  its window (ours) and its own programs. So our compositor now has
  `zwlr_data_control_manager_v1` (what clipboard tools such as `wl-copy` use;
  Mac changes are told when a window of ours becomes active), and the session
  starts `/usr/local/bin/linoxs-clipboard`, which copies text with `wl-paste
  --watch` and `wl-copy` between ours and the desktop's (KWin and labwc have
  data control too). GNOME's has none: its Xwayland's clipboard, with `xclip`,
  looked at each second. What was last copied is not copied back.
- **`wayland-0.lock`.** Our socket's lock was not held, so labwc took
  `wayland-0` as a stale socket and removed ours: nothing could reach the
  Mac's compositor by name after it started. Process 1 now holds the lock, as
  libwayland does.
- **"The Mac's browser"**, our entry for links (decision 0013), is listed by
  Plasma although hidden; started without a link it now opens the Mac's own
  browser.
- **Logging out** closes the window: Xfce's labwc ends with its session; KWin
  ends with Plasma (`--exit-with-session`), but Plasma's logout goes to
  `plasma-shutdown`, which waits for Plasma's session manager, and this
  session has none (it needs logind): with a program open, nothing happened.
  The session watches its bus (`dbus-monitor`) for that request and ends
  Plasma itself. GNOME as above. The clipboard bridge's
  watchers are clients of the Mac's window and would keep it open after the
  desktop has ended: it now ends with the desktop (its process id).
- Desktops made before these are brought up to date when next opened, or by
  `linoxs apps`, once (`envs/NAME/desktop-v6`); only marked so when every
  script went in. Opened from its Mac app or the Dock a desktop is `linoxs gui
  NAME /usr/local/bin/linoxs-desktop`, not `linoxs desktop`: that brings it up
  to date too (it did not, and an owner's GNOME kept its old size and Log Out).
- **No screen lock** (22 Dec 2026). An environment's user has no password,
  as nobody gave one, and `dev`'s Plasma ran as root: when Plasma locked
  itself after a while, only closing the window got out. Each desktop's
  locker is now off by the system's defaults, for every user: Plasma's
  `/etc/xdg/kscreenlockerrc` (`Autolock`, `LockOnResume`) and its Kiosk
  restriction `action/lock_screen` in `/etc/xdg/kdeglobals`, so that Lock
  Screen is not offered either; GNOME's schema defaults
  (`screensaver lock-enabled`, `lockdown disable-lock-screen`); Xfce's
  `xfce4-screensaver` in xfconf's defaults. A user's own setting still wins.
  Older desktops get it with the update above (`desktop-v6`).
- The update runs `linoxs run`, whose end may run `linoxs apps`, which runs
  the update: with both out of date they started each other without end
  (seen once, while making this). linoxs desktop's sessions now leave the
  apps alone (`LINOXS_APPS_FOLLOW=0`).

## Tested

`tools/window/desktop-test.py`: for each, the window at the size asked for, a
desktop drawn, a terminal started from the desktop (Xfce: its dock; Plasma:
KRunner; GNOME: the overview's search), a command typed in it that runs, and
its title and app name; text copied on the Mac read by the desktop's programs,
and text copied there on the Mac; GNOME's screen following its window; logging
out (as its menu does, over D-Bus) ending it and closing the window. All 28
checks pass (21 Dec 2026). Since 23 Dec 2026 also a variable given with
`linoxs desktop -e` in each one's terminal: 31 checks, all pass.

## Not done

- Drawn at one pixel a point: a little soft on a Retina screen (Plasma is
  sharp: KWin takes the scale).
- The clipboard between Mac and desktop is text only, not pictures.
- Only Debian 13 is set up for (`desktop add` takes Ubuntu's names too, untried).
