# Reliability: what was tried

Plan D.5. M4 Pro, macOS 26.7.3, Dec 2026. "Test" names what repeats it;
`tools/test-all.sh` runs them all.

| Tried | Result | Test |
|---|---|---|
| The Mac's disk full while a program writes (a 900 MB disk of its own) | The program gets "No space left on device", then the environment's disk becomes read-only. What was saved before is right. linoxs says that the Mac's disk is full. With room again and a new start it works, and e2fsck finds nothing | `tools/env/full-test.sh` |
| `create`, `copy`, `backup`, `restore` with no room | Each says why and leaves nothing behind | same |
| The environment's own disk full | "No space left on device"; it goes on after files are deleted | same |
| A VM killed while it writes | The run reports it; synced files are right; the journal repairs the disk at the next start (0.37 s instead of 0.25) | `tools/env/exit-test.sh` |
| Space of files that were being written then | Was lost on the Mac for good (about 570 MB in the test). Now it goes back at the next start | `tools/env/full-test.sh` |
| `backup` killed, or stopped with Ctrl-C | No backup under the name; leftovers go with the next command, or at once | `tools/env/backup-test.sh` |
| Damaged, cut off and foreign backup files (17 kinds) | All refused, nothing made, nothing written outside | same |
| Heavy load: 24 runs; 600 starts, eight at a time | Found three crashes, all fixed | `docs/upstream-bugs.md` |
| Compose: the VM killed under a running database | Data is right after a new start | `tools/m6/compose-test.sh` |
| Memory left after a day of tests | 22 GB were lost until a restart: a macOS bug that each new process set off. Avoided; the Linux test suite now costs none | `tools/memory/kept-test.py` |
| Many files changed on the Mac at once while it is busy, or macOS made to lose reports on purpose | Found changes that programs in Linux never heard of; fixed. Once since, 16 new files were reported as new twice; not seen again in the next 20 runs, cause not found | `tools/watch/exit-test.py` |
| All test sets at once, again and again | Found an interrupt that could get lost, so that a published port stopped answering; fixed | `docs/upstream-bugs.md`, 22 |
| Containers with `--rm`: 480, eight at a time, ended by themselves, by `rm -f`, after a restart or by Ctrl-C at any moment | Found three faults, all fixed: Ctrl-C lost while starting (two causes), `wait` without a status. Since then, in about 1,000 more: two left behind, as the test pressed Ctrl-C where a shell had it ignored (the test's fault, shown and fixed), and one of the kind run, `restart`, `stop` wrong, probably by the fault in the next line but that is not proven. 800 of only that kind were right; the test now says which command fails | `tools/m6/container-rm.py` |
| git compiled again and again for 40 minutes in three environments at once (own disk, volume, folder of the Mac), each paused in every round, one killed in every third; other tests beside it | 97 rounds, 291 builds: all the same, byte for byte; no growth of memory seen | `tools/env/soak.py` |
| A container whose machine ends at once, as its port on the Mac is taken | 24 of 400 `linoxs` commands were killed by macOS for writing to it, said nothing, and left a `--rm` container behind. Fixed; none of 800 since | `tools/m6/port-taken.py` |
| Ctrl-C in `linoxs run ENVIRONMENT` within the first 60 ms | 4 of 800 were lost, and the program went on: it had no process group yet that the signal could go to. Fixed; none of 2,800 since | `tools/env/interrupt.py` |

## Seen twice, under heavy load

- `tools/net/exit-test.py`, only when all sets run at once: many of 16
  connections to the guest failed together, and the next 64 worked. The error
  is macOS's, to the test's own sockets on the Mac: "No buffer space
  available" (ENOBUFS), so it had no network memory left. Whether linoxs uses
  more of it than it must is not measured. The test tries again after this
  error, and says so; any other error fails it.

## Not tried yet

- Starting an environment while the Mac's disk has no room at all. Now and then
  it cannot start until there is some: "mount /dev/ubda on /newroot:
  Input/output error", with our message on the full disk. Not looked into;
  probably ext4's journal, which has to be written out first. With room again
  it starts, with all that was saved. Seen under load only: 11 of 48 runs of
  `tools/env/full-test.sh`, eight at a time on a busy Mac ("reading still
  works"), so that test can fail in `test-all.sh`.
- The Mac asleep and awake again with an environment running.
  `tools/env/sleep-test.py` is there for it, and passes with `--dry` (no
  sleep, 23 Dec 2026), but has not been through a real sleep.
  The clock is seen to already: Linux's counter stands still while the Mac
  sleeps, so the time of day would have been behind afterwards. Now the host
  notices the sleep when a timer fires or an idle CPU wakes, at most about
  4 s later, and the kernel takes the time from the Mac again
  (`host/os-darwin/time.c`, `os-linoxs/clock.c`). `tools/env/clock-test.sh`
  checks that with the clock set back by hand and a sleep that is only
  pretended. A time that root set on purpose is lost then too. The uptime
  (`CLOCK_BOOTTIME`) does not count the sleep.
- A day of builds, and a week of real use.

## Backups

`linoxs backup NAME FILE` writes an ordinary `.tar.gz`: the disk
(`disk.ext4`), the image's settings and the options of `create`. The
environment must be stopped while it starts, for a moment: what is packed is an
APFS clone. `-` as FILE is standard output or input, for another Mac:
`linoxs backup dev - | ssh mac linoxs restore - dev`.

Not in it: folders of the Mac (`-v /path`) and named volumes. `backup` and
`restore` name them; look at them before using someone else's backup.

macOS's tar reports success for a damaged archive, so linoxs checks the gzip
checksums itself, and an environment appears only when all of them are right.
debian:13 with 60 MB of random data: 109 MB.
