# 0008: Environments

Date: 2026-12-19. Status: accepted (plan E.1). How named systems that keep
their changes are stored, started and shared.

## Decision

**Where.** `~/.linoxs/envs/NAME/` (or under `LINOXS_HOME`): the disk, the
image's settings, the options given to `create`, a lock, a socket and a
log. `cli/env.c` lists the files. Names are letters, digits, `_`, `.`, `-`.

**The disk is an APFS clone of the image's ext4 file, not an overlay.**
The plan expected a separate writable disk laid over the image. A clone
gives the same sharing, because macOS stores only the blocks that differ,
and is simpler inside: `/` is an ordinary ext4 filesystem. Software that
refuses to sit on an overlay (dockerd) can use it, and there is no copying
of whole files on first write. Removing the image does not affect an
environment made from it. `create` runs a short guest that adds a journal
(images have none) and, with `--size`, makes the filesystem larger. Later,
`linoxs update --size` does: a clone is grown, and takes its place.

**Command syntax.** `linoxs run NAME PROGRAM`. The first word names an
environment if it has no `/`, there is no `--root` or `--image`, and it
does not follow `--`. This takes nothing from `linoxs run ./program`:
without a root there is no PATH in which a bare name could be found. (With
`-v` there could be, so a name that is no environment is then still tried
as a program.)

**PROGRAM runs by itself**, without the image's entrypoint, as `docker
exec` does; with no PROGRAM the image's entrypoint and command run, as
`docker start` does. The working directory is `-w`, else the image's, else
the user's home. The Mac's current directory is not mounted, as with
`--image`.

**One keeper per running environment, and every program is its client.**
The first `run` starts a background process, the keeper, which starts
`linoxs-vm` and listens on the socket. Each `run` connects to it, and the
guest's init starts the program on its own terminal or pipes. Input,
output, window size, signals and exit status travel as frames
(`guest/init/session.h`) from the client through the keeper to init, over
the VM's own stdin and stdout. So:
- the first program is not special, and closing its terminal does not end
  the others;
- no kernel change was needed, and it works without a network;
- the keeper ends with the VM. Nothing runs when no environment does.

Each stream has its own 256 KiB window, so a stopped reader holds up only
its own program.

**Stopping.** After the last program the keeper stops the VM: init sends
SIGTERM to what is left (SIGKILL after 5 s), makes `/` read-only, which
writes everything out, and powers off. `start` keeps it up until `stop`.
A program that is started while the environment is stopping waits and
starts it again.

**One VM per disk.** The keeper starts only with the environment's lock
(`flock`), which `linoxs-vm` and `linoxs-net` inherit. The kernel releases
it when the last of the three has gone, however they ended. The socket
directory is private to the user.

**Options.** Those given to `create` are saved and come before the ones
given to `run`. `-v`, `-p`, `-m` and `--no-net` belong to the VM, so `run`
refuses them when the environment is already running.

**An ordinary user** (20 Dec 2026, part of plan S.4). Desktop programs do not want
to be root. So `create` notes a user in the file `person`, and `gui` and `apps`
(and with them desktops) use it unless `-u` says another. Since 22 Dec 2026
(the owner: a desktop and the apps in it should be the same user), also when
the image names a user of its own.

- It is called as on the Mac, and **has the same number** (501 for the Mac's
  first user). Shared folders show the Mac's numbers, so the usual 1000 could
  read there but not write.
- The guest makes it just before the first program that runs as it
  (`guest/init/person.c`): the entries in `/etc`, a home from `/etc/skel`, and a
  rule for `sudo` without password. So `create` takes no longer, and images
  without `useradd` (Alpine) have it too. `sudo` itself is for the owner to
  install. It is no barrier: whoever may run `linoxs` is root inside anyway.
- `run` and `shell` stay the image's user, as with Docker. Containers have
  no such user. An environment made earlier gets one at its first window
  (22 Dec 2026): its desktop then starts in the new home, so what root's held
  has to be copied over by hand (`.config`, `.local`, and paths in them that
  name `/root`); done so for the owner's `dev`.

Each guest can also look up its own host name now (a line in `/etc/hosts`, as
Docker's): `sudo` complained, and Java asks for it. A copy or a renamed
environment gets its new name there in place of the old one.

`linoxs copy` refuses when the Mac has less than 256 MB left. The copy itself
takes almost no room, but after it neither of the two can change a shared block
without: in a test the first one did not start until there was room again.

**A prepared disk is kept with each image** (20 Dec 2026, `cli/ready.c`). A new disk
needs a journal and room to grow, which a small VM gives it. That took most of the
time of `create` and half of that of `run -d`, and the result is the same for every
copy of an image. So the first one is kept as `images/ID/writable-1.ext4`, and the
next are clones of it. It goes with the image, and cannot become stale, as images
never change. `--size` still takes the VM.

Each clone then writes the blocks that preparing had changed over itself, about 20
MB, so that they are its own. On a full Mac a shared block cannot be changed, and
where that hits the journal, Linux makes the disk read-only or cannot mount it. With
only the journal made its own, 6 of 8 runs of `full-test.sh` could not mount the disk
again until there was room; with all of these blocks none of 8, as before the change.

`create` and `run -d` now refuse, as `copy` does, when the Mac has less than 256 MB
left.

### Ports by themselves (22 Dec 2026, plan R.2)

A program in an environment that listens on a TCP port is on the Mac's
`localhost` under the same number, without `-p`, as with VS Code's and
OrbStack's: `npm run dev` in an environment, then `http://localhost:5173` in
Safari.

- A process of init's (`guest/init/ports.c`, `linoxs-ports` in `ps`) reads
  `/proc/net/tcp` and `tcp6`: every second for half a minute after a change,
  else every three. It tells init "+PORT" or "-PORT"; init tells the keeper
  (`S_PORT`); the keeper tells `linoxs-net` over a socket pair
  (`--control`), which listens on the Mac's 127.0.0.1:PORT with
  `slirp_add_hostfwd` and stops with `slirp_remove_hostfwd`. So it is the
  path of `-p` ports, at run time.
- Listened on everywhere (`0.0.0.0`, `::`) or on 10.0.2.15: forwarded as is.
  On `127.0.0.1` or `::1` only, as many development servers do: the watcher
  listens on 10.0.2.15:PORT itself and relays each connection to the
  program's loopback address.
- Only 127.0.0.1 on the Mac: nothing in the environment is offered to the
  network by itself. A port the Mac has already is left alone (linoxs-net
  answers "no"); `-p` ports are left to `-p`.
- Containers do not get it, as docker's do not; `LINOXS_AUTO_PORTS=0` turns
  it off for an environment's start. `linoxs port ENV` and `ps` show them
  (`envs/NAME/ports-auto`).
- Cost, measured (M4 Pro, macOS 26.7.3, Alpine environment idle, CPU time of
  the VM process over 60 s): 0.25% of a CPU with it, 0.13% without.
- Test: `tools/net/auto-ports-test.py` (9 checks).

## Limits

- `fsync` reaches macOS, not necessarily the SSD's cells: a killed
  `linoxs-vm` loses nothing that was synced, but a power cut may.
- `/run` and `/tmp` are on the disk and are kept, as in a stopped and
  restarted Docker container.
- Terminal output makes two more hops than in a one-off run.
- Ports by themselves are TCP only; UDP needs `-p`.
- `linoxs run --image` stays a throwaway run unless it has `--name` or `-d`
  (decision 0012).
