# 0024: The Mac's home folder and drives in an environment

Status: done, 22 Dec 2026.

## Why

A desktop environment's person is the Mac's user, with the Mac's uid
(decision 0008). Their Linux programs should find their Mac files where the
Mac has them, without sharing folders one by one (the owner, 22 Dec 2026).

It goes one way. Linux programs see Mac files; the Finder does not show the
environments' files. To look at those, open a Linux file manager: Mac files
in Linux are a convenience, not a second place to keep things (the owner,
22 Dec 2026).

## What

**`--mac-files`**, an environment's setting (`create`, `update`, saved with
its other options; `--no-mac-files` turns it off). It counts from the
machine's next start. When it is on, init mounts (`mac_files`,
`linoxs-init.c`):

- the Mac user's home folder at its own path, `/Users/you`, and links
  `~/Mac` to it in the person's Linux home (`person.c`) and in root's (older
  desktops, made before the person, run as root); not if something of that
  name is there. The Linux home stays `/home/you`: dot-files of Linux
  programs do not mix with the Mac's.
- `/Volumes`, the drives. `linoxs-vm` shows in it only what the Finder
  shows: no hidden names, no symbolic links (the startup disk's own name is
  one, to `/`), no disk mounted `nobrowse` (disk images that linoxs and
  others mount for themselves). Nothing can be made in `/Volumes` itself.
  A drive that is not shown is refused by its path too.

The Mac side is the same grant as a shared folder (decision 0023): the CLI
puts the home folder on the kernel command line (`LINOXS_MAC`), and
`linoxs-vm` grants it and `/Volumes` (`grant.c`, `hostfs_drive_shown`).
Links out of them are refused as for any grant.

**Who gets it:** desktops made with `linoxs desktop new` (and the app's
New Desktop) have it on; plain environments have it off unless asked for.
Containers, one-off runs and Compose do not take it: they get the folders
they name with `-v`, as with Docker.

**In the Linoxs app:** a switch in New Environment and New Desktop (on for
a desktop), and on each environment's page, under "Shared from the Mac".

## What macOS does

- Folders that macOS guards (Desktop, Documents, Downloads, drives that are
  removable or on the network) may make macOS ask, the first time, whether
  the program that started linoxs (Terminal, the Linoxs app) may read them.
  A refusal shows in Linux as "Operation not permitted". Not tried here, so
  that no prompt was raised on the owner's Mac.
- The Time Machine disk is listed, but macOS refuses to read it ("Operation
  not permitted"), also to the Mac's own `ls`. It was not hidden: nothing
  cheap tells it apart.
- exFAT and FAT drives have no owners: their files show as the Mac user's.
- Most Mac disks ignore case. Linux programs that keep two names differing
  only in case in one folder (some source trees) do not work there; keep
  those in the environment's own disk.

## Limits

- Changing the setting needs a restart of the machine; `linoxs share` still
  adds a folder while it runs.
- Whether a drive is shown is checked on each call under `/Volumes` (an
  `lstat` and a `statfs`). Not measured; the home folder does not pay it.
- Not tried: a drive plugged in or ejected while the machine runs.

Checked by `tools/env/hostfs-test.sh` (34 checks, 7 of them for this) and
`tools/app/app-test.sh` (the New sheet with its switch).
