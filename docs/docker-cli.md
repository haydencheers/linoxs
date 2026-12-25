# Docker's command line and ours

Every command and option of docker 29.10.2 (the client in the image
`docker:cli`, 19 Dec 2026), and what linoxs does with it (plan B.5).
`tools/m6/docker-inventory.py` checks this file: that nothing of docker's is
missing, and that `linoxs run` accepts or refuses each option as said here.

- **same**: does what docker's does, as far as its user can tell
- **differs**: accepted, with another effect, given in the notes
- **no**: refused with an error; does not fit linoxs, or has no use here
- **to do**: refused today; useful, planned
- **out**: out of scope (the owner, 19 Dec 2026; building images came back on
  23 Dec 2026, decision 0026)

No option is ignored without a note here. What docker calls a container is
an environment in linoxs if it has a name or runs detached, and otherwise a
one-off run (decision 0012). `tools/m6/container-test.sh` gives the same
command lines to real docker and to linoxs and compares output and exit status;
messages on standard error have other words.

## Commands

A row covers all options of its command, unless a section below lists them.
`docker container X` is the same as `docker X`, and `docker image X` as
`docker X`, with `image ls` for `images`, `image rm` for `rmi`, and
`container ls` for `ps`; linoxs has both long forms.

| docker | linoxs | Notes |
|---|---|---|
| `run` | differs | Below. With `--name`, `--detach` or `--cidfile` as docker's; otherwise nothing is kept after the program ends, as with `--rm`. An environment is `linoxs env run`, not `run` |
| `create` | same | Makes a container, as docker's does. A named, lasting environment is `linoxs environment new NAME IMAGE` instead (decision 0028) |
| `start` | same | Below. Containers only; an environment is `linoxs env start` |
| `stop` | same | Below. The main program is not process 1, so without a handler of its own SIGTERM ends it at once |
| `rm` | same | Below. Environments too, if named |
| `ps` | same | Below. Containers only; `linoxs ls` lists environments |
| `exec` | same | Below |
| `attach` | differs | Below. One terminal at a time |
| `logs` | same | Below |
| `inspect` | same | Below. Fields without a meaning here are missing, so that asking for one is an error |
| `cp` | same | Below. Also if it is stopped; an environment is `linoxs env cp` |
| `kill` | same | Containers only |
| `wait` | same | |
| `restart` | same | |
| `stats` | differs | Below. Environments too. CPU is what its whole machine takes from the Mac, with its kernel; memory is what is not available inside (about 50 MB with nothing running), of all that machine has. `--format` takes only fields |
| `top` | differs | As `ps -ef`, without `ps` in the image; other options of `ps`: `linoxs exec NAME ps` |
| `port` | same | |
| `rename` | differs | Only while it is stopped |
| `update` | differs | Below. Counts from the next start: a machine's memory and CPUs are set when it starts. At least 64 MB. An environment is `linoxs env update`. Also `-v` and `--volume-rm GUEST`, linoxs's own: shared folders, files and volumes added or taken away; and `--mac-files`/`--no-mac-files` for environments; and `--size`, a larger disk for one that is stopped |
| `export` | same | Environments too. `/etc/hosts` and `/etc/resolv.conf` have what linoxs wrote there; docker's are empty. What is stopped is started for it without its program, as for `cp` |
| `diff` | same | Sorted by path; docker's are in the order its disk lists them. A container has a disk of its own here, not a layer: it is compared with the image's layers, so it takes a few seconds. A changed file is one of another size, time, mode or owner, as docker's layer would have it. Environments too, if made from an image |
| `pause`, `unpause` | same | The whole machine is held, and takes no CPU. `stop` and SIGKILL let it go on first, as docker's do. Environments too |
| `images` | differs | Below. Without `--format`, three columns and no heading. The ID is that of the image's configuration, the size what it takes unpacked |
| `pull` | same | Below |
| `load` | differs | Below; takes a file and a name |
| `rmi` | differs | Below; by name or ID. Also removes layers nothing uses. An image with containers can go: they have disks of their own |
| `login`, `logout` | same | Below; the password goes to the macOS keychain |
| `tag` | same | By name, not by ID |
| `push` | differs | One name at a time; `--all-tags` is refused. Sends an OCI manifest of the one image the name stands for (linux/arm64), not the index it was pulled with |
| `save` | same | An OCI image layout with docker's `manifest.json` too, which `docker load` and `linoxs load` take. `--platform` is accepted: there is only linux/arm64 |
| `history` | differs | Below; no sizes |
| `container prune` | same | Never environments (`linoxs environment new`) |
| `image prune` | same | Below. An image without a name goes at once here, so without `--all` there is little to delete |
| `volume create`, `volume ls`, `volume rm` | same | Below |
| `volume inspect` | same | Below. `Mountpoint` is the volume's disk, a file on the Mac |
| `volume prune` | same | Below. All volumes here have names, so only `--all` deletes any. Those of a container or environment stay, running or not |
| `volume update` | differs | linoxs's own: `--size SIZE` makes a volume larger that nothing uses. Docker's is for swarm |
| `version` | differs | linoxs's own, one line |
| `info`, `system info` | differs | The counts and the machine; no plugins, swarm or registry mirrors. `--format` takes the fields shown by `--format json` |
| `system df`, `system prune` | differs | Below. `df` lists environments in a row of their own; nothing prunes them. Sizes are what is not shared with other disks on the Mac |
| `events`, `system events` | no | No daemon that sees everything |
| `search` | no | Docker Hub's website does it |
| `network connect`, `network create`, `network disconnect`, `network inspect`, `network ls`, `network prune`, `network rm` | differs | Bridge networks, IPv4 /24 (decision 0020); `connect` and `disconnect` count from the next start; `create` takes `--subnet` and `--driver bridge` |
| `compose` | differs | Most of it: `linoxs compose up/down/ps/logs/exec/stop/start/restart/config`, one machine for each project (decision 0021), with `healthcheck` and `depends_on` conditions, and `build:` (`up --build`, `compose build`). Example: `examples/compose` |
| `import` | differs | Needs a name: linoxs keeps no unnamed images. Not from a URL. `--change` takes `ENV`, `CMD`, `ENTRYPOINT`, `WORKDIR`, `USER`, `STOPSIGNAL`; `LABEL`, `EXPOSE`, `VOLUME` and `ONBUILD` are accepted and have no effect here |
| `build`, `image build`, `buildx build` | differs | BuildKit in a container for each build (decision 0026). Takes `-t`, `-f`, `--build-arg`, `--target`, `--label`, `--secret` (`src=`, `env=`), `--no-cache`, `--pull`, `-q`, `--progress`, `-o DIR`, `-m`; linux/arm64 only; no URL contexts. Without `-t`, the image is named after the folder |
| `builder`, `buildx` (other than `build`), `bake`, `commit`, `container commit` | out | |
| `manifest` | out | Images for several kinds of CPU |
| `checkpoint` | no | Needs CRIU; experimental in docker |
| `context` | no | There is no daemon to choose |
| `plugin` | no | |
| `config`, `node`, `secret`, `service`, `stack`, `swarm` | no | Swarm: clusters of machines |

linoxs's own commands, which docker has not, are in `linoxs help`. One is
about Mac files: `share [--ro] NAME DIR`, a Mac folder in a running machine,
at the same path, until it stops; files opened from the Dock or with Open
With come in this way (decision 0023).

## Options of `run`

`create` takes the same, with the same answers.

| Option | linoxs | Notes |
|---|---|---|
| `--add-host` | same | `host-gateway` is the Mac, which machines also know as `host.linoxs.internal`; not `host.docker.internal` unless added |
| `--annotation` | no | Metadata for docker's runtimes |
| `--attach` | same | Streams not attached are dropped on the Mac, and kept in a container's log; not with `--detach` |
| `--blkio-weight`, `--blkio-weight-device` | no | Shares of a disk between containers; each run has its own |
| `--cap-add` | same | Programs have all capabilities, in a machine of their own, so it matters only after `--cap-drop ALL` |
| `--cap-drop` | same | |
| `--cgroup-parent`, `--cgroupns` | no | One machine for each run |
| `--cidfile` | same | |
| `--cpu-count`, `--cpu-percent`, `--io-maxbandwidth`, `--io-maxiops`, `--isolation` | no | Windows only |
| `--cpu-period`, `--cpu-quota` | differs | As `--cpus`: a number of CPUs, rounded up |
| `--cpu-rt-period`, `--cpu-rt-runtime` | no | |
| `--cpu-shares` | no | Shares between containers; macOS divides the CPUs |
| `--cpus` | differs | The number of CPUs the machine has, whole; docker's is a limit on time |
| `--cpuset-cpus`, `--cpuset-mems` | no | macOS chooses the cores |
| `--detach` | same | |
| `--detach-keys` | same | |
| `--device`, `--device-cgroup-rule` | no | No devices of the Mac are passed on |
| `--device-read-bps`, `--device-read-iops`, `--device-write-bps`, `--device-write-iops` | no | |
| `--dns`, `--dns-option`, `--dns-search` | same | |
| `--domainname` | same | |
| `--entrypoint` | same | |
| `--env`, `--env-file` | same | |
| `--expose` | same | |
| `--gpus` | no | B.3c |
| `--group-add` | same | |
| `--health-cmd`, `--health-interval`, `--health-retries`, `--health-start-interval`, `--health-start-period`, `--health-timeout`, `--no-healthcheck` | same | Containers only; a one-off run has nobody to tell |
| `--help` | same | |
| `--hostname` | same | |
| `--init` | differs | Ignored: always so. `--init systemd` is linoxs's own, for environments (decision 0016) |
| `--interactive` | differs | Input is always passed on; with `--detach` as docker's |
| `--network-alias` | same | Per container, for each of its networks (decision 0020) |
| `--ip` | same | With one `--network` of `linoxs network create`, an address in its subnet; kept from then on (decision 0020) |
| `--ip6`, `--link-local-ip` | no | Networks here are IPv4 only |
| `--link` | differs | `NAME[:ALIAS]` in `/etc/hosts`, with NAME's address on a network both are on, which it needs: each container is a machine of its own. Not docker's variables (`DB_PORT`...); docker itself calls `--link` old |
| `--mac-address` | same | eth0's |
| `--ipc`, `--pid`, `--userns`, `--uts` | no | Nothing to share them with |
| `--label` | same | Seen by `inspect` and `ps --filter label=` |
| `--label-file` | same | |
| `--log-driver`, `--log-opt` | differs | `json-file` (the default) and `local` keep output in a file of linoxs's own, `none` keeps nothing; `--log-opt max-size` and `max-file` as docker's (`local`: 20 MB and 5 files unless given), and `logs` reads the older files too. Other drivers are refused |
| `--memory` | differs | The machine's memory; docker's is a limit. Default 512 MB (environments 2 GB), not all there is |
| `--memory-reservation`, `--memory-swap`, `--memory-swappiness` | no | No swap |
| `--mount` | differs | `bind`, `volume`, `tmpfs`; not their less common options, which are refused |
| `--name` | same | |
| `--network` | differs | `none`, `bridge`, `default`, or a network of `linoxs network create` (decision 0020); `host` and `container:` are refused: each container is a machine of its own |
| `--oom-kill-disable`, `--oom-score-adj` | no | |
| `--pids-limit` | same | |
| `--platform` | differs | `linux/arm64` (the default), or `linux/amd64`, which runs under QEMU's user mode, for compatibility only and several times slower (decision 0022). Unlike docker, the name keeps both: without `--platform`, `run` takes the arm64 image |
| `--privileged` | differs | Ignored: always so, within the run's own machine, which reaches only the Mac folders it was given (decision 0023) |
| `--publish` | same | |
| `--publish-all` | differs | `-P`. TCP only: a UDP port needs `-p`, with the port on the Mac |
| `--pull` | differs | `missing`; others are refused |
| `--quiet` | differs | Ignored: the progress lines stay |
| `--read-only` | same | |
| `--restart` | same | `no`, `on-failure[:N]`, `always`, `unless-stopped`, with docker's waits; at login with `linoxs autostart on` (a launchd agent) in place of the daemon's start |
| `--rm` | same | Also if the container is killed or cannot start. Refused for an environment |
| `--runtime` | no | |
| `--security-opt` | differs | `no-new-privileges`; turning seccomp, AppArmor or SELinux off is accepted, as there is none; a seccomp profile is refused |
| `--shm-size` | differs | Without it `/dev/shm` may use half of the memory; docker's has 64 MB |
| `--sig-proxy` | differs | Always so; `false` is refused |
| `--stop-signal`, `--stop-timeout` | same | Without them the image's signal, then SIGTERM; 10 seconds |
| `--storage-opt` | no | `linoxs environment new --size` |
| `--sysctl` | same | Any the kernel has: docker allows some only |
| `--tmpfs` | same | |
| `--tty` | differs | There is a terminal if linoxs has one; with `--detach` as docker's |
| `--ulimit` | same | |
| `--umask` | same | |
| `--use-api-socket` | no | |
| `--user` | same | |
| `--volume` | same | A missing folder is made, as docker does. `chown` works in a shared folder; on the Mac the files stay yours (decision 0006) |
| `--volume-driver` | no | |
| `--volumes-from` | differs | A named volume can be in one machine at a time, so not from a container that runs. Folders of the Mac can |
| `--workdir` | same | |

Ours, not docker's: `--image`, `--root`, `--disk`, `--mem`, `--no-net`,
`--no-cwd`, `--debug`, and `--size` for `create` and `update`.

## Options of other commands that linoxs has

| Command | same | to do | no |
|---|---|---|---|
| `images` | `--all`, `--format` (only fields), `--no-trunc`, `--quiet` | `--digests`, `--filter` (only `reference`, `dangling`), `--tree` | |
| `pull` | `--quiet`, `--platform` (linux/amd64: under emulation) | | `--all-tags` |
| `load` | | `--input`, `--quiet` | `--platform` |
| `rmi` | `--force` | `--no-prune` | `--platform` |
| `history` | `--format` (only fields), `--no-trunc`, `--quiet` | `--human`, `--platform` | |
| `export` | `--output` | | |
| `login` | `--password`, `--password-stdin`, `--username` | | |
| `volume create` | | `--label` | `--driver`, `--opt`, and swarm's: `--availability`, `--group`, `--limit-bytes`, `--required-bytes`, `--scope`, `--secret`, `--sharing`, `--topology-preferred`, `--topology-required`, `--type` |
| `volume update` | | | swarm's: `--availability` |
| `volume ls` | `--format` (only fields), `--quiet` | `--filter` (only `name`, `dangling`, `driver`) | `--cluster` |
| `volume rm` | `--force` | | |
| `volume inspect` | `--format` | | |
| `inspect` | `--format`, `--type` (`container`, `image`, `volume`) | `--size` | |
| `cp` | `--archive`, `--follow-link`, `--quiet` | | |
| `stats` | `--all`, `--format`, `--no-stream`, `--no-trunc` | | |
| `update` | `--cpu-period`, `--cpu-quota`, `--cpus`, `--memory`, `--restart` | | `--blkio-weight`, `--cpu-rt-period`, `--cpu-rt-runtime`, `--cpu-shares`, `--cpuset-cpus`, `--cpuset-mems`, `--memory-reservation`, `--memory-swap`, `--pids-limit` |
| `image prune` | `--all`, `--force` | `--filter` | |
| `volume prune` | `--all`, `--force` | `--filter` | |
| `system df` | | `--format`, `--verbose` | |
| `system prune` | `--all`, `--force`, `--volumes` | `--filter` | |
| `start` | `--attach`, `--detach-keys`, `--interactive` | | `--checkpoint`, `--checkpoint-dir` |
| `stop` | `--signal`, `--timeout` | | |
| `restart` | `--signal`, `--timeout` | | |
| `kill` | `--signal` | | |
| `ps` | `--all`, `--last`, `--latest`, `--no-trunc`, `--quiet` | `--size`; `--filter` (only `name`, `id`, `status`, `health`, `label`), `--format` (only fields) | |
| `logs` | `--details`, `--follow`, `--since`, `--tail`, `--timestamps`, `--until` | | |
| `exec` | `--detach`, `--env`, `--env-file`, `--interactive`, `--privileged`, `--tty`, `--user`, `--workdir` | `--detach-keys` | |
| `attach` | `--detach-keys`, `--no-stdin` | `--sig-proxy` | |
| `container prune` | `--force` | `--filter` | |
| `rm` | `--force`, `--volumes` | | `--link` |

## `cp`, `top` and `inspect`

A container need not have `tar` or `ps`: linoxs's own init reads and writes the
files and lists the processes, and the Mac's `tar` does the other half of `cp`.
For `cp`, what is stopped is started without its program, its ports and its
network, and stopped again.

`cp` differs from docker's in this:

- Files that come to the Mac belong to its user, as in docker, and lose setuid and
  setgid, which would then give that user's rights to others.
- Files that go into a container lose what only the Mac has (Finder's notes,
  access control lists).
- Into a folder shared with the Mac, they belong to the Mac's user.

`--format` takes the part of Go's templates that is in use: fields, variables,
`index`, `json`, `range`, `if`, `with`, pipes, comparisons, `join`, `split`,
`upper`, `lower`, `len`, `print`, `println`, `printf` (`%s`, `%d`, `%v`, `%q`).
Anything else is an error. A whole part printed as it is (`{{.State}}`) looks
different, as here it has names: `map[Dead:false ...]`.

The address in `NetworkSettings` is the one in the container's own machine. The
Mac cannot reach it, as with docker on a Mac; use a published port.
