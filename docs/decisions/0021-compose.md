# 0021: Compose files, one machine for each project

Status: built, 22 Dec 2026 (plan R.8).

## What

`linoxs compose up` reads `compose.yaml` (or `-f FILE`) and runs its
services without Docker: one Linux kernel for the whole project, each service
in namespaces of its own inside it. `down [-v]`, `ps`, `logs [-f]`,
`exec [-T]`, `stop`, `start`, `restart` and `config` work as in Docker
Compose; `-p NAME` and `--project-directory` too.

The owner chose this over a machine for each service (22 Dec 2026): "it'll be
wasteful to have a Linux kernel per container for a stack."

## How

- **The file** (`cli/compose-file.c`): read with libyaml (MIT, linked in;
  `brew install libyaml` to build). `${VAR}`, `${VAR:-default}`, `${VAR:?msg}`
  and the rest come from the environment, then from `.env`. Keys this does
  not carry out are named, not ignored silently: `build` and
  `network_mode` are refused; keys it does not know are reported as not carried out yet. A few that have nothing to do
  here (`labels`, `logging`, `privileged`, `deploy`, `container_name`,
  `platform`...) are taken without a word.
- **The machine** is an environment, `compose-PROJECT`, made once from
  alpine:3.21 with `iproute2` and `nftables`. `guest/compose/linoxs-compose`
  (static, built by `tools/guest/build.sh`) is copied in at each `up`. The
  machine's options are rewritten by each `up` from the file; when they
  change, the machine starts afresh.
- **Each service's root** is a volume, `PROJECT_SERVICE_root`, cloned from
  its image's disk (APFS clone, so it costs nothing until written). It is
  made anew when the image changes, as Compose makes a new container; kept
  otherwise, so a service's own files outlive `stop` and `up`.
- **Named volumes** are linoxs volumes `PROJECT_NAME` (external ones keep
  their name), mounted in the machine and bound into each service. Folders
  of the Mac (`./site:/usr/share/nginx/html`) are shared with the machine
  as with `-v`, then bound in.
- **Inside** (`linoxs-compose`): a bridge `lnx0`, 10.90.0.1/24; for each
  service a network namespace `lc-SERVICE` with a veth on the bridge at
  10.90.0.N (in the file's order). nftables masquerades the services' way
  out through eth0 and sends published ports on to the service. Each service
  runs in its own mount, PID, UTS and IPC namespaces, chrooted into its root,
  with `/etc/hosts` listing every service's name and aliases, as the image
  and the file say (user, working directory, environment, entry point and
  command). One supervisor for each service keeps its state and log and
  restarts it by its `restart:` policy, with Docker's backoff (100 ms,
  doubling to 60 s, from 100 ms again after 10 s of running).
- **Published ports** go `-p HOST:HOST` on the machine (the way every
  container's do), then nftables sends HOST on to 10.90.0.N:CONTAINER.
- **Order**: services start after those in their `depends_on`; a loop is an
  error. A condition is waited for: `service_healthy` (an error if that
  service has no health check, and `up` fails if it turns unhealthy) and
  `service_completed_successfully` (it must exit 0).
- **Health checks**: the file's `healthcheck`, and what it leaves out, the
  image's HEALTHCHECK, as Docker merges them. The service's supervisor runs
  the check in the service's namespaces, as the service's user; a check that
  takes longer than its timeout is killed with all it started. Interval,
  timeout, start period, start interval and retries count as Docker's
  (defaults 30 s, 30 s, none, 5 s, 3).
  `ps` shows `running (healthy)`.
- **Stopping** (22 Dec 2026): each service's supervisor sends its
  `stop_signal` (else the image's, else SIGTERM), waits its
  `stop_grace_period` (default 10 s), then sends SIGKILL; services stop in
  the file's order backwards. `linoxs stop compose-PROJECT`, and so
  `restart` and `rm -f` of the machine, stops the services that way first;
  only then does the machine shut down, which on its own would give every
  process SIGTERM at once and 5 s.
- **PID 1**: a service's program is PID 1 of its PID namespace, as in
  Docker, so the kernel gives it only the signals it has a handler for: a
  program with none for SIGTERM (`sleep`, many shell scripts) is stopped
  only by SIGKILL at the end of its grace. `init: true` keeps the
  supervisor's own small init as PID 1, which passes signals on to the
  program and takes in orphans, as Docker's `--init` does.
- **`up` without `-d`** shows the services' output, each line headed with its
  service, and stops them on Ctrl-C.

## Why namespaces, not one network namespace (a pod)

Many Compose files have two services on the same port (two web apps on 80,
say). One namespace for all of them would refuse the second. Each service
here has its own address, as in Docker.

## Measured

M4 Pro, 24 GB, macOS 26.7.3. nginx:alpine, redis:8-alpine and an
alpine:3.21 `sleep`, 30 s after start, physical footprint of each VM process
(`linoxs ls`): one machine 192 MiB; three machines (`linoxs run -d` each)
102 + 122 + 62 = 286 MiB. `up -d` of four services with the machine already
made: 2 s (`tools/compose/compose-test.py`, 23 checks).

## Limits

- 15 disks for each machine (the kernel's 16, less the machine's own): a
  root for each service plus each named volume. More is refused with a
  reason.
- `build:` is refused: linoxs does not build images (decision: dropped).
- IPv4 only; one network for the project (`networks:` gives aliases only).
- No `docker compose` API. For files this does not take (`build:`),
  Docker's own Compose in an environment remains a last resort
  (`tools/m6/compose-test.sh`, D.4); `examples/compose` is the same
  application for `linoxs compose`.
