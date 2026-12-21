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

All draw with the processor (pixman, Qt Quick's software renderer, llvmpipe).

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

Without systemd GNOME stops at once (it asks logind for the session). It needs
a session bus of its own (`dbus-run-session`): with the environment's,
programs it starts (Terminal) went to the Mac's windows. And a UTF-8 locale:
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

## Tested

`tools/window/desktop-test.py`: for each, the window at the size asked for, a
desktop drawn, a terminal started from the desktop (Xfce: its dock; Plasma:
KRunner; GNOME: the overview's search), a command typed in it that runs, and
the window's close ending it. 12 of 12 checks pass.

## Not done

- Drawn at one pixel a point: a little soft on a Retina screen (Plasma is
  sharp: KWin takes the scale).
- Only Debian 13 is set up for (`desktop add` takes Ubuntu's names too, untried).
