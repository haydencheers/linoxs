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
- `ls` and `env ls` list environments only; containers are `ps`'s. So the
  app, which reads that list, shows environments only.
- A name of the wrong kind among several (`rm web dev`) refuses them all,
  before any is touched.
- `ps --in NAME` takes either kind: it only looks.
- `stats` with no name shows running containers; `env stats`, environments.
- A container may still use `--volumes-from` an environment.
- `env ls` leaves out the machines of Compose projects. `ls --format json`
  keeps them, which the app and tests read, and the `env` verbs still work on
  one if it is named, as `linoxs compose` itself uses them.

## Tested

Apple M4 Pro, macOS 26.7.3, 24 Dec 2026.

- `tools/env/kinds-test.py`: every command against an environment, a
  container, a Compose machine and nothing, both ways (337 checks).
- `tools/app/ui-test.py`: the app's buttons, menus, sheets and menu bar,
  pressed in the app itself, and the exact `linoxs` words each one runs (19
  cases and the list of environments). Not covered: the programs grid's
  tiles, which open Mac apps, and the desktop itself, whose command is only
  recorded.
- `tools/test-all.sh`: all sets pass but `app`, whose two screenshot checks
  need the screen unlocked, and `m3`, which passes on its disk as built
  (`SKIP_ROOTFS=1`): rebuilding it needs Apple's `container` service.
- `tools/env/soak.py`: 25 rounds in about 8 minutes, nothing differed.
- Not run: `sleep-test.py`, which needs the Mac to sleep.

Faults the tests found in stage 2, all fixed: calls from inside linoxs that
still used bare verbs (stopping a Compose project's services, which lost their
grace periods; drag and drop in Linux windows, which did nothing), and `ls`
listing containers, which the app then showed with buttons that failed.

Stage 1 had left `linoxs desktop new` broken (its script still used
`create NAME --image`), and some Python tests with it.
