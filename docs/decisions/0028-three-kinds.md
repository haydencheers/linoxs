# 0028: Containers, environments and compose projects, each with its own commands

Status: **being done, 24 Dec 2026.** The owner asked for this (24 Dec 2026),
after `linoxs create alpine alpine` made a container called `fair_robin`, not an
environment called `alpine`. Stage 1 (below) is in; stage 2 (enforcement) is
next.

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
- **Stage 2 (next):** enforcement — a bare docker verb given an environment's
  name refuses it and points to `env`, and an `env` verb given a container's
  name does the reverse. This is what finally removes the overlap; it needs
  every test that stops/removes an environment by a bare verb moved to the `env`
  form, so it is its own pass.

## Open: `run`

`run IMAGE` makes a container; `run NAME` runs a program in an environment. Like
docker's own `run`, it is special, and linoxs already tells the two apart (an
existing environment's name versus an image). It is left as the one deliberate
overlap, to settle in stage 2.

## Tested

Smoke tests, 24 Dec 2026 (Apple M4 Pro, macOS 26.7.3): `create alpine:3` with
`--image` gives the migration message; `env new NAME IMAGE` makes an
environment; `env ls`, `env rm`, and an unknown `env` verb behave; `compose ls`
lists projects. The test suites were moved from `create NAME --image` to
`environment new NAME IMAGE`.
