# 0023: What a machine may reach of the Mac's files

Status: done, 22 Dec 2026.

## Why

hostfs (UML's, `host/os-darwin/hostfs.c`) takes a Mac path when it is
mounted, and root in a machine may mount it: before this,
`mount -t hostfs none /m -o /Users/you` in any container or environment
reached every file the Mac's user can, for reading and writing. Programs
have all capabilities within their machine (`--privileged` is always so),
so nothing inside a machine can be the boundary. It has to be `linoxs-vm`,
the Mac process that does what hostfs asks.

Upstream UML knows this: its help for the kernel option `hostfs=DIR` says
that without it "a user inside UML can mount anything" the running user
can. That option was not enough here: it confines all mounts to one folder,
where a machine has several (`-v`, its working directory, `--root`), and a
symbolic link on the Mac inside that folder still leads out of it.

Files opened from the Dock or with the Finder's Open With were copied into
`~/Dropped`, so what a program saved stayed in the copy (the owner, 22 Dec
2026: "changes aren't saved").

## What

**`linoxs-vm` reaches only what the machine was given** (`grant.c`):

- from its kernel command line, which only the CLI writes: each `-v` folder
  or file (`LINOXS_VOL`, also a run's working directory and a program's own
  folder), and `--root` (`LINOXS_ROOT`, read-only);
- while it runs, from its keeper on a socket of their own
  (`LINOXS_GRANT_FD`, `S_GRANT`): `linoxs share [--ro] NAME DIR`.

Nothing in the machine can add to these: the socket is the keeper's and
`linoxs-vm`'s, not the machine's. A grant is kept as `realpath()` gives it.
A path is reached if it is a grant or under one, with no `.` or `..`; to
change it, the grant must not be read-only. A shared file (`-v FILE:...`)
gives its folder only to be looked at, not listed: init mounts the folder
out of the program's sight to show the one file (`linoxs-init.c`).

**No symbolic link leads out.** Each call refuses a link anywhere in its
path: `O_NOFOLLOW_ANY`, `AT_SYMLINK_NOFOLLOW_ANY`, `RENAME_NOFOLLOW_ANY`
(macOS 11 to 13). The kernel resolves the path, so a folder swapped for a
link while a call runs is refused too. The few calls with no such flag
(`mkdirat`, `symlinkat`, `mknodat`, `readlinkat`) act on the last name in
its folder, opened so. A link that a program makes is still a link: it is
followed in the machine, by Linux, among the machine's own files.

The FSEvents watches (`watch.c`) are checked the same way: a folder is
watched only where it really is (`realpath()`), and only if that is a grant.

**`linoxs share`** grants a folder to a running machine, then has init
mount it at the same path (`share`, one of init's own programs, `own.c`), in
the programs' mount namespace (systemd's too). It lasts until the machine
stops.

**Dock and Open With, and drops from the Mac** (`window/drop.m`): a file in
no shared folder has its folder shared (a folder: itself), and is opened
where it is, at its Mac path. A program that saves a new file and renames
it over the old (most do) changes the Mac's file. A folder that would give
too much is not shared: `/`, `/Users`, a disk's top (`/Volumes/X`), the
home folder, `/private/tmp` and `/private/var`. A file right in one of
those, a file promised by another program (it is only for now), or a
machine started by an older linoxs, is copied into `~/Dropped` as before.

## What it costs

Measured on an M4 Pro, macOS 26.7.3, 22 Dec 2026: `alpine:3.21`, a shared
folder of 20 folders of 100 small files, each workload five times; mean of
three runs, before (HEAD 8a4b117) and after:

| | before | after |
|---|---|---|
| `find -type f` | 12 ms | 10–12 ms |
| `stat` of each file | 19 ms | 21 ms |
| `cat` of all | 56 ms | 58 ms |
| 300 files made and removed | 35 ms | 37 ms |

A first version opened each path's folder (6 µs a call, against 0.55 µs for
`lstat`): `stat` took 6 times as long. The flags above cost nothing that
was measured; the folder is opened only for the four calls named.

## Deleting what was listed (`rm -r`)

Found while measuring the above, and older than it: `rm -r` (busybox's) of
a folder in a share stopped with "Directory not empty" once it had more
files than one `getdents` call returns. hostfs's kernel half opened the Mac
folder again for each `getdents` and skipped as many entries as its
position; macOS's `telldir()` cookies mean nothing to a new stream, so the
port's positions are counts (`seek_dir`). A program that deletes what it
has read then skipped as many entries as it had deleted. Neither
`readdir()` nor `getdirentries64()` gives a cookie for each entry on APFS
(`d_seekoff` is 0), so the Mac side cannot do better.

So the kernel keeps each open directory's Mac stream until the directory is
closed (kernel fork, `hostfs: keep a directory's host stream between
readdirs`, in `kernel/patches/`). It opens it again, and skips, only when a
program seeks elsewhere (`rewinddir`, `seekdir`). An entry that does not
fit in the program's buffer is kept for its next call. busybox's `rm -r`
and `find -delete`, and Debian's `rm -r` and `find -delete`, now empty a
folder of 800 files.

A program that seeks back to a position after deleting may still see the
skip; none that was tried does.

## Limits

- Files in a shared folder are the Mac user's (uid 501 here). A program
  whose user has another uid may not change them, as with `-v`; a desktop
  environment's person has the Mac's uid (decision 0008).
- What `linoxs share` gave is gone when the machine stops; the folders made
  for it stay, empty.
- `-v` paths are matched as the CLI wrote them, after `realpath()`. On a
  case-insensitive disk, a path written with other capitals is refused, not
  let through.

Checked by `tools/env/hostfs-test.sh` (27 checks: a container, `--root`,
deleting a listed folder, an environment, Compose) and
`tools/window/drop-test.py` (13 checks).
