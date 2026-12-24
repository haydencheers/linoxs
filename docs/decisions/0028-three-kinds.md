# 0028: Containers, environments and compose projects, each with its own commands

Status: **done, 24 Dec 2026.** The owner asked for this (24 Dec 2026),
after `linoxs create alpine alpine` made a container called `fair_robin`, not an
environment called `alpine`. Both stages (below) are in.

## The problem

One verb meant two things. `create NAME --image IMAGE` made an environment (NAME
first); `create [OPTIONS] IMAGE [CMD]` made a container (IMAGE first, docker's
way). The same word flipped the meaning of its first argument on whether
`--image` was there. And many verbs acted on both an environment and a container
by a bare name (`rm`, `start`, `stop`, `restart`, `update`, `inspect`, `cp`),
while `ls` meant environments and `ps` meant containers. It read fine to whoever
wrote it and trapped everyone else.

## The decision: three kinds

Like `docker swarm`, where services have their own commands apart from
containers, linoxs has three kinds of thing, each with its own command set:

1. **Containers** — the bare docker verbs, for containers only: `run`, `create`,
   `ps`, `start`, `stop`, `restart`, `rm`, `logs`, `exec`, `cp`, `inspect`,
   `kill`, `pause`/`unpause`, `stats`, `top`, `rename`, `port`, `update`,
   `prune`, and the image verbs. Full docker compatibility.
2. **Environments** — everything under `linoxs environment`, and the shorter
   `linoxs env`: `new, ls, rm, start, stop, restart, shell, gui, apps, ssh, cp,
   copy, backup, restore, up, update, inspect, share`. `environment new NAME
   IMAGE` makes one (NAME first, as `desktop new NAME KIND` already was). The
   verbs with no docker meaning (`shell, gui, apps, ssh, up, ls, backup,
   restore, copy`) are **also** kept bare, as shortcuts; the ones a container
   shares are not, so there is no overlap there.
3. **Compose projects** — their own kind, under `linoxs compose`, not identical
   to docker's CLI (the owner's call). `compose ls` lists the projects (stacks);
   `compose ps` lists the containers in one. A project is backed by a machine
   named `compose-NAME`, but that is not shown as an environment: `env ls` does
   not list it, and the env verbs do not touch it, so the backing machine does
   not leak.

`create` no longer makes environments: given `--image` it says to use
`environment new`. There is no deprecation period — the old environment forms
were not used anywhere outside this repository's own tests, which are updated.
The Mac app is updated to the new forms so it keeps working.

## Stages

- **Stage 1 (done, 24 Dec 2026):** `create` is container-only; `environment` /
  `env` is the namespace, with `new` and the env verbs; `compose ls`. This is
  additive for the shared verbs — `env rm`, `env start` and the rest hand off to
  the container code, which already acts on an environment named to it. The
  tests, docs and app move to `environment new`.
- **Stage 2 (done, 24 Dec 2026):** enforcement. A bare docker verb given an
  environment's name refuses it and names the `env` form; an `env` verb given a
  container's name does the reverse. `run NAME` no longer runs in an
  environment: that is `env run NAME PROGRAM`, and `run` is docker's alone.

## What stage 2 settled

- `env` takes these docker words as well: `exec, rename, export, diff, top,
  stats, pause, unpause, port`. Each already worked on an environment by its
  bare name, and refusing that without another way in would have lost it. Other
  docker words (`ps`, `images`, `prune`, `logs`, ...) are not `env` commands.
- `ps --in NAME` takes either kind: it only looks.
- `stats` with no name shows running containers; `env stats`, environments.
- A container may still use `--volumes-from` an environment.
- `env ls` leaves out the machines of Compose projects. `ls --format json`
  keeps them, which the app and tests read, and the `env` verbs still work on
  one if it is named, as `linoxs compose` itself uses them.

## Tested

Apple M4 Pro, macOS 26.7.3, 24 Dec 2026. All checks pass in `container-test`
(44), `docker-flags-test` (55), `app-test` (16), `inside-test` (13),
`compose-test.py` (29), `tools/m6/compose-test.sh` (7), `systemd-test` (90),
`volume-test` (40), `backup-test` (39), `exit-test` (38), `hostfs-test` (35),
`project-test` (28), `network-test` (24), `full-test` (22), `restart-test` (18),
`ssh-test` (15), `grow-test` (15), `auto-ports-test` (9) and `ls-test` (7).
`linoxs desktop new` made an Xfce desktop. Not run: the window, sound, GPU,
amd64 and soak tests, whose invocations are converted but untried, and the Mac
app's buttons by hand.

The one fault the tests found in stage 2 itself: shutting down a Compose
machine stops its services first with an `exec` from inside linoxs, which was
still the bare one and so was refused. Services then lost their grace
periods.

Stage 1 had left `linoxs desktop new` broken (its script still used
`create NAME --image`), and some Python tests with it; fixed in stage 2.
