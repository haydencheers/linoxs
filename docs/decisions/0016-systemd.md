# 0016: systemd in environments

Status: agreed by the owner on 20 Dec 2026 (plan S.1), after a trial by hand. Built
the same day, with the logins (S.4); see the end.

## The question

Our own init is process 1 in an environment and starts only what it is asked to.
So `systemctl` does not work and packages' services do not start. systemd wants
to be process 1 itself. Who gives way?

**A. systemd is process 1**, and our session server (decision 0008) becomes one of
its services. As on a real machine. But our init does what systemd knows nothing
of: shared folders, volumes, published ports, the program's exit status, shutting
down after the last program. That would have to be written again around it, and
differently for each version of systemd. If systemd does not start, nobody can get
in to repair it.

**B. Our init stays process 1, and systemd runs in a process space of its own**
(a PID namespace, as in a container). It sees itself as process 1. Programs that
`run`, `shell`, `gui` and `ssh` start are put into that space.

## Decision: B

- **An option, off by default:** `linoxs create dev --image fedora:43 --init
  systemd`. Other environments, containers and one-off runs stay as they are, in
  speed and memory too.
- It starts with the environment, and programs wait until it is up. `linoxs start`
  keeps it running, as today. Without `start` the environment still stops after the
  last program, and its services with it.
- `linoxs stop` asks systemd to shut down first, so that services end in order.
- Our init masks what makes no sense here: loading modules, udev, consoles.
- If the image has no systemd, `create` says so (Debian's and Ubuntu's images do
  not have it: `apt-get install systemd-sysv dbus`).
- If systemd fails to start, `linoxs shell` still works, outside of it, and says so.

Later, in S.4: `shell` and `gui` become logins of the ordinary user (decision
0008), so that all share one D-Bus and one `systemd --user`.

Owner, 21 Dec 2026: `run` and `shell` are the user that the image names (its
`USER`), unless the command line names one (`-u`); an image that names none
gives root. That was already so, and `tools/env/exit-test.sh` now checks it
with an image that names one (memcached). `gui` alone takes the ordinary user
when the image's is root or none, as desktop programs do not want root.

## What the trial showed

Debian 13 (systemd 257) and Fedora 43 (systemd 258), by hand in the way of B, with
today's kernel and no change to linoxs:

| | Debian 13 | Fedora 43 |
|---|---|---|
| `systemctl is-system-running` | `running` | `running` |
| Start until then | 2.4 s, of which PostgreSQL's own start script 2.2 s; 0.17 s by systemd's count before it was installed | 0.25 s, with PostgreSQL |
| Shutdown | 0.18 to 0.20 s | 0.08 to 0.09 s |
| Memory more | 76 to 85 MiB, with PostgreSQL | 93 to 99 MiB, with PostgreSQL |

Five runs each, alone on the M4 Pro with macOS 26.7.3, timed inside in steps of
10 ms.

Also working in both: PostgreSQL as a service, its data there after a shutdown and
a new start of systemd; the journal; a timer; `logind` with a session for a user
and `/run/user/501`. On Debian without masking one unit failed
(`systemd-modules-load`).

A login needs the class `user` (`XDG_SESSION_CLASS`), or systemd 258 takes it for
a background job and starts no `systemd --user`. With it, that and the user's
D-Bus ran in both.

Not tried: Ubuntu, nginx and Docker as services, `gui` inside it, sleep and wake of
the Mac, and an environment that is killed while services write.

## As built

`guest/init/systemd.c`; `tools/env/systemd-test.sh` checks it in Debian 13, Ubuntu
24.04 and Fedora 43. It differs from the proposal in this:

- **`create` does not say that the image has no systemd; the first program does.**
  Debian's and Ubuntu's images do not have it, so one has to be able to install it
  in the environment. Until then all runs as without the option.
- If systemd does not start, programs run outside of it, and each says so.
- `--init systemd` can also be given to `run` and `start`, for that start only.
  Docker's `--init` has no value, so only this very word after it is one.

How it works:

- Our init starts programs straight in systemd's PID namespace. They are its
  children all the same, so exit status, signals and terminals are as before.
- systemd tells it when all has been started, through `NOTIFY_SOCKET`. Programs and
  `linoxs start` wait for that, a minute at most. Our init then closes this socket:
  systemd 257 and later write to it while they shut down as well, and would wait
  for ever once it is full.
- What is masked is masked in `/run`, which is new at each start, so the disk is as
  its distribution made it. `tmp.mount` is among it: `/tmp` stays on the disk, and
  folders that are shared into it stay visible.
- `/etc/hostname` gets the environment's name at each start.
- `linoxs stop` gives services a minute instead of 5 s; `stop -t` as it says.
- In it, `systemctl poweroff` stops the environment and `systemctl reboot` starts
  systemd again.

Limit: a folder shared into `/run` is hidden, as systemd has its own `/run`.

### Logins (S.4)

`guest/init/login.c`. Each program that `run`, `shell` or `gui` starts asks logind
for a session before it begins, root's as well as an ordinary user's. So logind
makes `/run/user/UID` and starts that user's `systemd --user` and D-Bus, and all
programs of one user share them. The session ends with the program.

- We ask logind over D-Bus ourselves, as `pam_systemd` does, and **do not go through
  PAM**: our init is linked statically and cannot load PAM's modules. So what other
  PAM modules set up does not happen: limits from `/etc/security/limits.conf`,
  `/etc/environment`, a keyring unlocked by the password.
- `linoxs ssh` is left out: there sshd makes the login, with PAM.
- Without logind (Debian and Ubuntu: the package `libpam-systemd`) or the system's
  D-Bus, programs run as before, without a session.
- A D-Bus for the user needs `dbus-user-session` on Debian and Ubuntu. Without it
  each `gui` starts its own, as without systemd.
- Process 1 keeps the session open, not the program, which may close files that it
  does not know.

Windows on a shared D-Bus: `linoxs gui nautilus`, given twice, is one Nautilus. The
second command opens a window in the first one and ends. Each command is still a
process of its own on the Mac. Programs tell only one of these about their menus,
the one that has the name on the bus, and it passes that on to the others
(`window/menus.m`). What D-Bus or `systemd --user` starts by itself opens its windows
in the latest `linoxs gui` of that user.

### What desktops expect on top (S.5)

Tried in Debian 13 with `--init systemd`; links and notifications work without it
too (decision 0013).

| | Needs in the environment | What it does here |
|---|---|---|
| Open a link (`xdg-open`, GLib, Qt, `$BROWSER`) | nothing | Opens on the Mac, also from `linoxs shell` |
| Notifications | nothing | The Mac's |
| Portals: link, notification | `xdg-desktop-portal-gtk` | The same, through the two above |
| Portal: choose a file | same | GTK's window, showing Linux's files, not the Mac's own dialog |
| Portal: documents (Flatpak) | same | Starts. It needs FUSE, which the kernel now has |
| Portals: screenshot, screen sharing | a desktop's own portal | Not there |
| Passwords (`org.freedesktop.secrets`) | `gnome-keyring` | Works. It asks for a password of its own in a window, at first to set one: without PAM no login unlocks it. The Mac's keychain is not used |
| polkit | `polkitd` | Runs and answers. Programs that ask for an administrator's password cannot go on: the ordinary user has none. `sudo` asks for none |

FUSE is for all environments, with systemd or not: `sshfs`, AppImages, `rclone
mount`. Tried: `bindfs`, `squashfuse`.
