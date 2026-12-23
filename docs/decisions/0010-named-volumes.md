# 0010: Named volumes

Date: 2026-12-19. Status: accepted (plan D.3a). Storage that outlives the
environment or run that uses it, for databases above all.

## Decision

**Syntax as docker's.** `-v NAME:GUEST[:ro][,nocopy]`, `--mount
type=volume,source=NAME,target=GUEST`, and `linoxs volume create`, `ls`,
`rm`. A volume is made when it is first used. A word without a `/` is a
volume's name, as in docker; until now it was a directory if there was one of
that name. When there is one, linoxs says that the volume was meant and how to
write the directory (`./NAME`).

**Each volume is an ext4 filesystem in a sparse file**,
`~/.linoxs/volumes/NAME/disk.ext4`, attached as a disk of its own
(`/dev/ubdb` and on). When this was decided, a directory of the Mac could not keep Linux
owners; now it can (decision 0006), but a volume is still faster, and knows upper
and lower case. The file
takes what is stored in it; space that is freed inside goes back to the Mac.
A new one takes 8 MB. `--size` is a limit, 100 GB by default, and cannot be
changed later.

**A new volume starts with the image's files** at its place, with owners,
modes, links, attributes and times, as in docker; `nocopy` turns this off.
The guest's init copies them (`guest/init/volume.c`). A mark on the volume
says that a copy is under way: if the VM is killed meanwhile, the next start
begins the copy again. The same happens whenever the volume is empty.

**One VM at a time.** Two kernels that mount one disk destroy it. `linoxs-vm`
and its network helper hold a lock on the volume (`flock`), which macOS
releases when they are gone, however they ended. Another run or environment is
refused, and so is `rm`. This differs from docker, where several containers can
share a volume; here programs share one by running in one environment.

**`rm` also refuses a volume that an environment names in its saved options**,
running or not, as docker does.

**At the end the volumes are closed cleanly**: after a one-off run's program
has ended, init kills what it left behind and makes the volumes read-only.
After a kill, ext4's journal repairs the filesystem at the next mount. What was
synced is there.

## Answers to the plan's other questions

- An environment that is already running cannot get another volume, as it
  cannot get any other `-v`. The limit is 15 volumes for each VM.
- `-v GUEST` without a name, and `VOLUME` in an image, still do nothing. In
  docker they make an unnamed volume, which keeps data out of the container's
  layer; here the data is on the environment's disk, or gone after a one-off
  run.

## Limits

- As for environments: `fsync` reaches macOS, not necessarily the SSD's cells.
  A killed VM loses nothing that was synced, but a power cut may.
- No drivers. A volume grows by hand only: `linoxs volume update --size`, while
  nothing uses it (plan R.15), and never shrinks.
