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
(images have none) and, with `--size`, makes the filesystem larger.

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

## Limits

- `fsync` reaches macOS, not necessarily the SSD's cells: a killed
  `linoxs-vm` loses nothing that was synced, but a power cut may.
- `/run` and `/tmp` are on the disk and are kept, as in a stopped and
  restarted Docker container.
- Terminal output makes two more hops than in a one-off run.
- `linoxs run --image` stays a throwaway run unless it has `--name` or `-d`
  (decision 0012).
