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

## Seen once, not explained

- `tools/net/exit-test.py`, in a run of all sets: 16 of 16 connections to the
  guest failed at once, after about 30 ms, and the next 64 worked. Not again in
  28 runs of it alone or three at a time, and 2 runs of all sets. macOS had
  refused requests for network memory, which may be the reason. The test now
  prints the error.

## Not tried yet

- The Mac asleep and awake again with an environment running.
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
